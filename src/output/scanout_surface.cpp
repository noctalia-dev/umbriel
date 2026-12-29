#include "output/scanout_surface.h"

#include "wlr.h"

namespace umbriel {

  ScanoutSurface::ScanoutSurface(wlr_output* output) {
    m_outputCommit.notify = onOutputCommit;
    wl_signal_add(&output->events.commit, &m_outputCommit);
    m_outputDestroy.notify = onOutputDestroy;
    wl_signal_add(&output->events.destroy, &m_outputDestroy);
  }

  ScanoutSurface::~ScanoutSurface() { detach(); }

  void ScanoutSurface::detach() {
    set(nullptr);
    if (m_outputCommit.link.next != nullptr) {
      wl_list_remove(&m_outputCommit.link);
      wl_list_remove(&m_outputDestroy.link);
    }
  }

  void ScanoutSurface::onOutputDestroy(wl_listener* listener, void*) {
    ScanoutSurface* self;
    self = wl_container_of(listener, self, m_outputDestroy);
    self->detach();
  }

  void ScanoutSurface::onOutputCommit(wl_listener* listener, void* data) {
    ScanoutSurface* self;
    self = wl_container_of(listener, self, m_outputCommit);
    const auto* event = static_cast<const wlr_output_event_commit*>(data);
    // A non-scene commit may disable the output or replace its buffer. The scoped SceneCommit
    // listener runs after this one and publishes a new owner only for its own accepted buffer.
    if (!event->output->enabled || (event->state->committed & WLR_OUTPUT_STATE_BUFFER) != 0) {
      self->set(nullptr);
    }
  }

  void ScanoutSurface::set(wlr_surface* surface) {
    if (m_surface == surface) {
      return;
    }
    if (m_surface != nullptr) {
      wl_list_remove(&m_unmap.link);
      wl_list_remove(&m_destroy.link);
    }
    m_surface = surface;
    if (surface != nullptr) {
      m_unmap.notify = onUnmap;
      m_destroy.notify = onDestroy;
      wl_signal_add(&surface->events.unmap, &m_unmap);
      wl_signal_add(&surface->events.destroy, &m_destroy);
    }
  }

  void ScanoutSurface::onUnmap(wl_listener* listener, void*) {
    ScanoutSurface* self;
    self = wl_container_of(listener, self, m_unmap);
    self->set(nullptr);
  }

  void ScanoutSurface::onDestroy(wl_listener* listener, void*) {
    ScanoutSurface* self;
    self = wl_container_of(listener, self, m_destroy);
    self->set(nullptr);
  }

  bool ScanoutSurface::active(wlr_surface* surface) {
    // A commit affects every output showing the surface. Don't pipeline if any of them may compose it.
    bool scannedOut = false;
    wlr_surface_output* membership;
    wl_list_for_each(membership, &surface->current_outputs, link) {
      if (!membership->output->enabled) {
        continue;
      }
      wl_listener* listener = wl_signal_get(&membership->output->events.commit, onOutputCommit);
      if (listener == nullptr) {
        return false;
      }
      ScanoutSurface* owner;
      owner = wl_container_of(listener, owner, m_outputCommit);
      if (owner->surface() != surface) {
        return false;
      }
      scannedOut = true;
    }
    return scannedOut;
  }

} // namespace umbriel
