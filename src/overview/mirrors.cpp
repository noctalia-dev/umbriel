#include "config/config.h"
#include "layer/layer_surface.h"
#include "output/output.h"
#include "overview/overview.h"
#include "server/color_manager.h"
#include "server/server.h"
#include "view/view.h"
#include "workspace/workspace.h"
// clang-format off
#include <memory>
#include <vector>
#include "wlr.h"
// clang-format on

namespace umbriel {

  namespace {
    bool rejectInput(wlr_scene_buffer* /*buffer*/, double* /*sx*/, double* /*sy*/) { return false; }

    wlr_scene_buffer* sourceBufferForSurface(wlr_scene_node* node, wlr_surface* surface) {
      if (node->type == WLR_SCENE_NODE_BUFFER) {
        wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(node);
        wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
        return sceneSurface != nullptr && sceneSurface->surface == surface ? buffer : nullptr;
      }
      if (node->type != WLR_SCENE_NODE_TREE) {
        return nullptr;
      }
      wlr_scene_tree* tree = wlr_scene_tree_from_node(node);
      wlr_scene_node* child = nullptr;
      wl_list_for_each(child, &tree->children, link) {
        if (wlr_scene_buffer* buffer = sourceBufferForSurface(child, surface)) {
          return buffer;
        }
      }
      return nullptr;
    }
  } // namespace

  // The size `surface` is shown at in its view, through the view's scene buffer `source`. It differs from the surface
  // size when the view draws the surface scaled.
  void Overview::viewSurfaceSize(wlr_scene_buffer* source, const wlr_surface* surface, int* width, int* height) {
    if (wlr_scene_surface* sceneSurface = source != nullptr ? wlr_scene_surface_try_from_buffer(source) : nullptr) {
      wlr_scene_surface_get_size(sceneSurface, width, height);
      return;
    }
    *width = surface->current.width;
    *height = surface->current.height;
  }

  // -: background mirrors

  void Overview::collectDesktopSurfaces(const Output& output, std::vector<DesktopEntry>& out) const {
    out.clear();
    if (!config().overview.workspaceWallpaper) {
      return;
    }
    // Scene child order is bottom to top, so walking the two layer trees in place reproduces what renders below the
    // windows. Children that are not a mapped layer surface (an unmap snapshot, for instance) have no surface to
    // mirror and drop out here.
    for (const uint32_t layer : {ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM}) {
      wlr_scene_tree* layerTree = output.layerTree(layer);
      if (layerTree == nullptr) {
        continue;
      }
      wlr_scene_node* child = nullptr;
      wl_list_for_each(child, &layerTree->children, link) {
        if (child->type != WLR_SCENE_NODE_TREE || !child->enabled) {
          continue;
        }
        wlr_scene_tree* tree = wlr_scene_tree_from_node(child);
        for (const auto& candidate : m_server->layerSurfaces()) {
          if (!candidate->mapped() || candidate->scene() == nullptr || candidate->scene()->tree != tree) {
            continue;
          }
          wlr_surface* surface = candidate->layerSurface()->surface;
          if (surface->buffer == nullptr || surface->current.width <= 0 || surface->current.height <= 0) {
            break;
          }
          out.push_back({.surface = surface, .tree = tree});
          break;
        }
      }
    }
  }

  void Overview::clearDesktop(OutputState& state) const {
    for (const auto& source : state.desktop) {
      wl_list_remove(&source->commit.link);
      wl_list_remove(&source->destroy.link);
    }
    state.desktop.clear();
    for (WorkspaceBackground& background : state.workspaceBackgrounds) {
      for (const auto& mirror : background.mirrors) {
        wl_list_remove(&mirror->outputSample.link);
        wl_list_remove(&mirror->frameDone.link);
        if (mirror->buffer != nullptr) {
          wlr_scene_node_destroy(&mirror->buffer->node);
        }
      }
      background.mirrors.clear();
    }
  }

  void Overview::refreshDesktop(OutputState& state) {
    std::vector<DesktopEntry> resolved;
    collectDesktopSurfaces(*state.output, resolved);
    bool same = resolved.size() == state.desktop.size();
    for (size_t index = 0; same && index < resolved.size(); ++index) {
      same = state.desktop[index]->surface == resolved[index].surface;
    }
    if (same) {
      // A surface keeps its scene tree, but the tree can be reparented between layers, so refresh the pointer the
      // mirror geometry reads.
      for (size_t index = 0; index < resolved.size(); ++index) {
        state.desktop[index]->tree = resolved[index].tree;
      }
      return;
    }

    clearDesktop(state);
    state.desktop.reserve(resolved.size());
    for (const DesktopEntry& entry : resolved) {
      auto source = std::make_unique<DesktopSurface>();
      source->overview = this;
      source->state = &state;
      source->surface = entry.surface;
      source->tree = entry.tree;
      source->commit.notify = onDesktopSurfaceCommit;
      wl_signal_add(&entry.surface->events.commit, &source->commit);
      source->destroy.notify = onDesktopSurfaceDestroy;
      wl_signal_add(&entry.surface->events.destroy, &source->destroy);
      state.desktop.push_back(std::move(source));
    }
    for (WorkspaceBackground& background : state.workspaceBackgrounds) {
      createRowMirrors(state, background);
    }
    syncDesktopMirrors(state);
  }

  void Overview::createRowMirrors(OutputState& state, WorkspaceBackground& background) const {
    if (background.content == nullptr) {
      return;
    }
    background.mirrors.reserve(state.desktop.size());
    // Created in stack order, above the fill: scene child order is what keeps a bottom-layer copy over the wallpaper.
    for (const auto& source : state.desktop) {
      wlr_scene_buffer* buffer = wlr_scene_buffer_create(background.content, nullptr);
      if (buffer == nullptr) {
        continue;
      }
      (void)umbrielfx_scene_node_share_capture_policy(&buffer->node, &source->tree->node);
      wlr_scene_buffer_set_filter_mode(buffer, WLR_SCALE_FILTER_BILINEAR);
      wlr_scene_buffer_set_continuous_sampling(buffer, true);
      buffer->point_accepts_input = rejectInput;
      auto mirror = std::make_unique<DesktopMirror>();
      mirror->source = source.get();
      mirror->buffer = buffer;
      mirror->outputSample.notify = onDesktopMirrorOutputSample;
      wl_signal_add(&buffer->events.output_sample, &mirror->outputSample);
      mirror->frameDone.notify = onDesktopMirrorFrameDone;
      wl_signal_add(&buffer->events.frame_done, &mirror->frameDone);
      background.mirrors.push_back(std::move(mirror));
    }
  }

  void Overview::syncDesktopMirrors(const OutputState& state) const {
    for (const WorkspaceBackground& background : state.workspaceBackgrounds) {
      for (const auto& mirror : background.mirrors) {
        wlr_surface* surface = mirror->source->surface;
        // The surface holds the authoritative committed buffer; a scene buffer may already have released the client
        // one after importing its texture.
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
        wlr_scene_buffer_set_buffer_with_options(mirror->buffer, committed, &options);
        if (committed == nullptr) {
          continue;
        }
        wlr_fbox src{};
        wlr_surface_get_buffer_source_box(surface, &src);
        wlr_scene_buffer_set_source_box(mirror->buffer, &src);
        wlr_scene_buffer_set_transform(mirror->buffer, surface->current.transform);
        // layoutOutput owns the destination geometry; only the color description follows the live node.
        if (wlr_scene_buffer* live = sourceBufferForSurface(&mirror->source->tree->node, surface)) {
          wlr_scene_buffer_copy_color(mirror->buffer, live);
        }
        if (ColorManager* colorManager = m_server->colorManager()) {
          colorManager->applySurfaceDescriptionToBuffer(surface, mirror->buffer);
        }
      }
    }
  }

  bool Overview::desktopSourceBox(const DesktopSurface& source, wlr_box& out) {
    // The output's layer trees sit at its origin and hold every layer surface as a direct child, so the child's own
    // offset is already output-local. Layout coordinates are unavailable here: the bottom layer is disabled while its
    // copies stand in, and wlr_scene_node_coords reports nothing through a disabled ancestor.
    if (!source.tree->node.enabled) {
      return false;
    }
    out = {source.tree->node.x, source.tree->node.y, source.surface->current.width, source.surface->current.height};
    return out.width > 0 && out.height > 0;
  }

  wlr_scene_buffer* Overview::desktopSourceBuffer(const DesktopSurface& source) {
    return sourceBufferForSurface(&source.tree->node, source.surface);
  }

  void Overview::onDesktopSurfaceCommit(wl_listener* listener, void* /*data*/) {
    DesktopSurface* source = nullptr;
    source = wl_container_of(listener, source, commit);
    source->overview->syncDesktopMirrors(*source->state);
    source->overview->layoutOutput(*source->state);
    wlr_output_schedule_frame(source->state->output->wlr());
  }

  void Overview::onDesktopSurfaceDestroy(wl_listener* listener, void* /*data*/) {
    DesktopSurface* source = nullptr;
    source = wl_container_of(listener, source, destroy);
    OutputState* state = source->state;
    wl_list_remove(&source->commit.link);
    wl_list_remove(&source->destroy.link);
    // Drop this surface's copies only. Re-resolving here would re-bind a surface that is already being destroyed;
    // the next layout notices the shorter stack and rebuilds from what is left.
    for (WorkspaceBackground& background : state->workspaceBackgrounds) {
      std::erase_if(background.mirrors, [source](const std::unique_ptr<DesktopMirror>& mirror) {
        if (mirror->source != source) {
          return false;
        }
        wl_list_remove(&mirror->outputSample.link);
        wl_list_remove(&mirror->frameDone.link);
        if (mirror->buffer != nullptr) {
          wlr_scene_node_destroy(&mirror->buffer->node);
        }
        return true;
      });
    }
    std::erase_if(state->desktop, [source](const std::unique_ptr<DesktopSurface>& candidate) {
      return candidate.get() == source;
    });
    wlr_output_schedule_frame(state->output->wlr());
  }

  void Overview::onDesktopMirrorOutputSample(wl_listener* listener, void* data) {
    DesktopMirror* mirror = nullptr;
    mirror = wl_container_of(listener, mirror, outputSample);
    auto* event = static_cast<wlr_scene_output_sample_event*>(data);
    wlr_surface* surface = mirror->source->surface;
    // No wl_surface.enter here: a mirrored surface leaves its outputs exactly as a window behind a card does.
    if (event->direct_scanout) {
      wlr_presentation_surface_scanned_out_on_output(surface, event->output->output);
    } else {
      wlr_presentation_surface_textured_on_output(surface, event->output->output);
    }
    if (wlr_linux_drm_syncobj_surface_v1_state* sync = wlr_linux_drm_syncobj_v1_get_surface_state(surface);
        sync != nullptr && event->release_timeline != nullptr) {
      wlr_linux_drm_syncobj_v1_state_add_release_point(
          sync, event->release_timeline, event->release_point, event->output->output->event_loop
      );
    }
  }

  void Overview::onDesktopMirrorFrameDone(wl_listener* listener, void* data) {
    DesktopMirror* mirror = nullptr;
    mirror = wl_container_of(listener, mirror, frameDone);
    auto* event = static_cast<wlr_scene_frame_done_event*>(data);
    // The real bottom layer is hidden, so these copies are what keeps its clients drawing. A second row's copy finds
    // the callback list already empty.
    wlr_surface_send_frame_done(mirror->source->surface, &event->when);
  }

  // -: card surfaces

  void Overview::syncCardBuffer(CardSurface& entry) {
    wlr_surface* surface = entry.surface;
    if (surface == nullptr || entry.buffer == nullptr) {
      return;
    }

    wlr_scene_buffer_set_buffer_options options{
        .damage = &surface->buffer_damage,
        .wait_timeline = nullptr,
        .wait_point = 0,
    };
    if (wlr_linux_drm_syncobj_surface_v1_state* sync = wlr_linux_drm_syncobj_v1_get_surface_state(surface)) {
      options.wait_timeline = sync->acquire_timeline;
      options.wait_point = sync->acquire_point;
    }
    // A scene buffer may clear its `buffer` pointer after importing a texture and releasing the client buffer. The
    // surface retains the authoritative committed buffer, including for hidden workspaces.
    wlr_buffer* committed = surface->buffer != nullptr ? &surface->buffer->base : nullptr;
    if (committed == nullptr) {
      options.damage = nullptr;
    }
    wlr_scene_buffer_set_buffer_with_options(entry.buffer, committed, &options);

    // Presentation state comes from the surface's committed state, NEVER from the view's scene buffers: workspace
    // slides clip those (applyPresentation → applyPresentedCrop), and a window parked on a hidden workspace keeps the
    // sliver crop. Copying it smears subsurface-presented content (games) into a single stretched line. layoutCard then
    // re-crops the root surface and re-scales every entry for the thumbnail.
    wlr_fbox src{};
    wlr_surface_get_buffer_source_box(surface, &src);
    wlr_scene_buffer_set_source_box(entry.buffer, &src);
    int width = 0;
    int height = 0;
    viewSurfaceSize(entry.sourceBuffer, surface, &width, &height);
    wlr_scene_buffer_set_dest_size(entry.buffer, width, height);
    wlr_scene_buffer_set_transform(entry.buffer, surface->current.transform);
    wlr_scene_buffer_set_opaque_region(entry.buffer, &surface->opaque_region);

    // Protocol-derived display properties (alpha-modifier, color management)
    // are clip-independent, so the view's scene buffer is a safe source.
    if (wlr_scene_buffer* source = entry.sourceBuffer) {
      wlr_scene_buffer_set_opacity(entry.buffer, source->opacity);
      wlr_scene_buffer_copy_color(entry.buffer, source);
    }
    // Scene surfaces reset their color state on every commit. This passive
    // mirror may copy that state before the render boundary repairs it, so
    // apply the authoritative committed description directly to the mirror.
    if (ColorManager* colorManager = entry.card->overview->m_server->colorManager()) {
      colorManager->applySurfaceDescriptionToBuffer(surface, entry.buffer);
    }
  }

  void Overview::forEachCardSurface(Card* card, void (*visit)(wlr_surface*, int, int, void*)) {
    View* view = card->view;
    wlr_surface* root = view->rootSurface();
    if (root == nullptr) {
      return;
    }
    CardWalk own{.card = card, .view = view};
    wlr_surface_for_each_surface(root, visit, &own);
    if (view->attachments().empty()) {
      return;
    }
    // A dialog hangs in the window's frame, so the scene holds both at their real offset.
    wlr_scene_buffer* rootBuffer = sourceBufferForSurface(&view->sceneTree()->node, root);
    if (rootBuffer == nullptr) {
      return;
    }
    int rootX = 0;
    int rootY = 0;
    wlr_scene_node_coords(&rootBuffer->node, &rootX, &rootY);
    const auto walk = [&](const auto& self, const View* parent) -> void {
      for (View* dialog : parent->attachments()) {
        wlr_surface* surface = dialog->rootSurface();
        wlr_scene_buffer* buffer =
            surface != nullptr ? sourceBufferForSurface(&dialog->sceneTree()->node, surface) : nullptr;
        if (buffer != nullptr) {
          int x = 0;
          int y = 0;
          wlr_scene_node_coords(&buffer->node, &x, &y);
          CardWalk offset{.card = card, .view = dialog, .dx = x - rootX, .dy = y - rootY};
          wlr_surface_for_each_surface(surface, visit, &offset);
        }
        self(self, dialog);
      }
    };
    walk(walk, view);
  }

  void Overview::addCardSurface(wlr_surface* surface, int sx, int sy, void* data) {
    const auto* walk = static_cast<const CardWalk*>(data);
    Card* card = walk->card;
    wlr_scene_buffer* source = sourceBufferForSurface(&walk->view->sceneTree()->node, surface);
    if (source == nullptr) {
      return;
    }
    wlr_scene_buffer* buffer = wlr_scene_buffer_create(card->surfaceTree, nullptr);
    if (buffer == nullptr) {
      return;
    }
    auto entry = std::make_unique<CardSurface>();
    entry->card = card;
    entry->view = walk->view;
    entry->surface = surface;
    entry->sourceBuffer = source;
    entry->buffer = buffer;
    entry->sx = sx + walk->dx;
    entry->sy = sy + walk->dy;
    entry->isRoot = surface == card->view->rootSurface();
    wlr_scene_buffer_set_filter_mode(buffer, WLR_SCALE_FILTER_BILINEAR);
    wlr_scene_buffer_set_continuous_sampling(buffer, true);
    buffer->point_accepts_input = rejectInput;
    entry->commit.notify = onCardSurfaceCommit;
    wl_signal_add(&surface->events.commit, &entry->commit);
    entry->destroy.notify = onCardSurfaceDestroy;
    wl_signal_add(&surface->events.destroy, &entry->destroy);
    entry->outputSample.notify = onCardBufferOutputSample;
    wl_signal_add(&buffer->events.output_sample, &entry->outputSample);
    entry->frameDone.notify = onCardBufferFrameDone;
    wl_signal_add(&buffer->events.frame_done, &entry->frameDone);
    syncCardBuffer(*entry);
    card->surfaces.push_back(std::move(entry));
  }

  void Overview::syncCardSurface(wlr_surface* surface, int sx, int sy, void* data) {
    const auto* walk = static_cast<const CardWalk*>(data);
    for (const auto& entry : walk->card->surfaces) {
      if (entry->surface == surface) {
        // A surface given a new subsurface role has a new scene node; the old one went with the old role.
        entry->sourceBuffer = sourceBufferForSurface(&walk->view->sceneTree()->node, surface);
        if (entry->sourceBuffer == nullptr) {
          return;
        }
        entry->inTree = true;
        entry->sx = sx + walk->dx;
        entry->sy = sy + walk->dy;
        syncCardBuffer(*entry);
        return;
      }
    }
    addCardSurface(surface, sx, sy, data);
  }

  void Overview::syncCardSurfaces(Card* card) {
    for (const auto& entry : card->surfaces) {
      entry->inTree = false;
    }
    forEachCardSurface(card, syncCardSurface);
  }

  void Overview::onCardSurfaceDestroy(wl_listener* listener, void* /*data*/) {
    CardSurface* entry;
    entry = wl_container_of(listener, entry, destroy);
    Card* card = entry->card;
    wl_list_remove(&entry->commit.link);
    wl_list_remove(&entry->destroy.link);
    wl_list_remove(&entry->outputSample.link);
    wl_list_remove(&entry->frameDone.link);
    if (entry->buffer != nullptr) {
      wlr_scene_node_destroy(&entry->buffer->node);
      entry->buffer = nullptr;
    }
    std::erase_if(card->surfaces, [entry](const std::unique_ptr<CardSurface>& candidate) {
      return candidate.get() == entry;
    });
  }

  void Overview::onCardBufferOutputSample(wl_listener* listener, void* data) {
    CardSurface* entry;
    entry = wl_container_of(listener, entry, outputSample);
    auto* event = static_cast<wlr_scene_output_sample_event*>(data);
    wlr_output* output = event->output->output;
    if (event->direct_scanout) {
      wlr_presentation_surface_scanned_out_on_output(entry->surface, output);
    } else {
      wlr_presentation_surface_textured_on_output(entry->surface, output);
    }
    if (wlr_linux_drm_syncobj_surface_v1_state* sync = wlr_linux_drm_syncobj_v1_get_surface_state(entry->surface);
        sync != nullptr && event->release_timeline != nullptr) {
      wlr_linux_drm_syncobj_v1_state_add_release_point(
          sync, event->release_timeline, event->release_point, output->event_loop
      );
    }
  }

  void Overview::onCardBufferFrameDone(wl_listener* listener, void* data) {
    CardSurface* entry;
    entry = wl_container_of(listener, entry, frameDone);
    auto* event = static_cast<wlr_scene_frame_done_event*>(data);
    wlr_surface_send_frame_done(entry->surface, &event->when);
  }

} // namespace umbriel
