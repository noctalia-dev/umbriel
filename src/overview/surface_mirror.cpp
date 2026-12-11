#include "overview/surface_mirror.h"

#include "server/color_manager.h"
#include "wlr.h"

namespace umbriel {

  namespace {
    // Copies are pure output: hit testing runs off the overview's own boxes.
    bool rejectInput(wlr_scene_buffer* /*buffer*/, double* /*sx*/, double* /*sy*/) { return false; }
  } // namespace

  SurfaceMirror::SurfaceMirror(wlr_surface* surface, SurfaceMirrorOwner owner) : m_surface(surface), m_owner(owner) {
    m_commit.notify = onCommit;
    wl_signal_add(&surface->events.commit, &m_commit);
    m_destroy.notify = onDestroy;
    wl_signal_add(&surface->events.destroy, &m_destroy);
  }

  SurfaceMirror::~SurfaceMirror() {
    if (m_listening) {
      wl_list_remove(&m_commit.link);
      wl_list_remove(&m_destroy.link);
    }
    for (const auto& copy : m_copies) {
      // Released first, so destroying the node does not call back into a half-destroyed mirror.
      releaseCopy(*copy);
      wlr_scene_node_destroy(&copy->buffer->node);
    }
  }

  wlr_scene_buffer* SurfaceMirror::addCopy(wlr_scene_tree* parent) {
    wlr_scene_buffer* buffer = wlr_scene_buffer_create(parent, nullptr);
    if (buffer == nullptr) {
      return nullptr;
    }
    wlr_scene_buffer_set_filter_mode(buffer, WLR_SCALE_FILTER_BILINEAR);
    wlr_scene_buffer_set_continuous_sampling(buffer, true);
    buffer->point_accepts_input = rejectInput;
    auto copy = std::make_unique<Copy>();
    copy->mirror = this;
    copy->buffer = buffer;
    copy->outputSample.notify = onCopyOutputSample;
    wl_signal_add(&buffer->events.output_sample, &copy->outputSample);
    copy->frameDone.notify = onCopyFrameDone;
    wl_signal_add(&buffer->events.frame_done, &copy->frameDone);
    copy->nodeDestroy.notify = onCopyNodeDestroy;
    wl_signal_add(&buffer->node.events.destroy, &copy->nodeDestroy);
    m_copies.push_back(std::move(copy));
    return buffer;
  }

  void SurfaceMirror::sync(wlr_scene_buffer* live, ColorManager* colorManager) const {
    wlr_surface* surface = m_surface;
    // A scene buffer may clear its `buffer` pointer after importing a texture and releasing the client buffer. The
    // surface retains the authoritative committed buffer, including for hidden workspaces.
    wlr_buffer* committed = surface->buffer != nullptr ? &surface->buffer->base : nullptr;
    wlr_scene_buffer_set_buffer_options options{
        .damage = committed != nullptr ? &surface->buffer_damage : nullptr,
        .wait_timeline = nullptr,
        .wait_point = 0,
    };
    if (wlr_linux_drm_syncobj_surface_v1_state* sync = wlr_linux_drm_syncobj_v1_get_surface_state(surface)) {
      options.wait_timeline = sync->acquire_timeline;
      options.wait_point = sync->acquire_point;
    }
    for (const auto& copy : m_copies) {
      wlr_scene_buffer_set_buffer_with_options(copy->buffer, committed, &options);
    }
    if (committed == nullptr) {
      return;
    }
    // Presentation state comes from the surface's committed state, NEVER from the view's scene buffers: workspace
    // slides clip those (applyPresentation → applyPresentedCrop), and a window parked on a hidden workspace keeps the
    // sliver crop. Copying it smears subsurface-presented content (games) into a single stretched line. Callers
    // re-crop and re-scale every copy for their own geometry.
    wlr_fbox src{};
    wlr_surface_get_buffer_source_box(surface, &src);
    for (const auto& copy : m_copies) {
      wlr_scene_buffer_set_source_box(copy->buffer, &src);
      wlr_scene_buffer_set_transform(copy->buffer, surface->current.transform);
      if (live != nullptr) {
        wlr_scene_buffer_copy_color(copy->buffer, live);
      }
      // Scene surfaces reset their color state on every commit. This passive copy may take that state before the
      // render boundary repairs it, so apply the authoritative committed description directly.
      if (colorManager != nullptr) {
        colorManager->applySurfaceDescriptionToBuffer(surface, copy->buffer);
      }
    }
  }

  void SurfaceMirror::onCommit(wl_listener* listener, void* /*data*/) {
    SurfaceMirror* mirror = nullptr;
    mirror = wl_container_of(listener, mirror, m_commit);
    if (mirror->m_owner.commit != nullptr) {
      mirror->m_owner.commit(mirror->m_owner.owner);
    }
  }

  void SurfaceMirror::onDestroy(wl_listener* listener, void* /*data*/) {
    SurfaceMirror* mirror = nullptr;
    mirror = wl_container_of(listener, mirror, m_destroy);
    wl_list_remove(&mirror->m_commit.link);
    wl_list_remove(&mirror->m_destroy.link);
    mirror->m_listening = false;
    // The owner may delete the mirror here: touch nothing after.
    if (mirror->m_owner.destroy != nullptr) {
      mirror->m_owner.destroy(mirror->m_owner.owner);
    }
  }

  void SurfaceMirror::onCopyOutputSample(wl_listener* listener, void* data) {
    Copy* copy = nullptr;
    copy = wl_container_of(listener, copy, outputSample);
    auto* event = static_cast<wlr_scene_output_sample_event*>(data);
    wlr_surface* surface = copy->mirror->m_surface;
    wlr_output* output = event->output->output;
    // No wl_surface.enter here: a mirrored surface leaves its outputs exactly as a window behind a card does.
    if (event->direct_scanout) {
      wlr_presentation_surface_scanned_out_on_output(surface, output);
    } else {
      wlr_presentation_surface_textured_on_output(surface, output);
    }
    if (wlr_linux_drm_syncobj_surface_v1_state* sync = wlr_linux_drm_syncobj_v1_get_surface_state(surface);
        sync != nullptr && event->release_timeline != nullptr) {
      wlr_linux_drm_syncobj_v1_state_add_release_point(
          sync, event->release_timeline, event->release_point, output->event_loop
      );
    }
  }

  void SurfaceMirror::onCopyFrameDone(wl_listener* listener, void* data) {
    Copy* copy = nullptr;
    copy = wl_container_of(listener, copy, frameDone);
    auto* event = static_cast<wlr_scene_frame_done_event*>(data);
    // The real surface is hidden, so these copies are what keeps its client drawing. A second copy finds the callback
    // list already empty.
    wlr_surface_send_frame_done(copy->mirror->m_surface, &event->when);
  }

  void SurfaceMirror::onCopyNodeDestroy(wl_listener* listener, void* /*data*/) {
    Copy* copy = nullptr;
    copy = wl_container_of(listener, copy, nodeDestroy);
    SurfaceMirror* mirror = copy->mirror;
    releaseCopy(*copy);
    std::erase_if(mirror->m_copies, [copy](const std::unique_ptr<Copy>& candidate) { return candidate.get() == copy; });
  }

  void SurfaceMirror::releaseCopy(Copy& copy) {
    wl_list_remove(&copy.outputSample.link);
    wl_list_remove(&copy.frameDone.link);
    wl_list_remove(&copy.nodeDestroy.link);
  }

} // namespace umbriel
