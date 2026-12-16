#pragma once

#include <wayland-server-core.h>

struct wlr_compositor;

namespace umbriel {

  // wlroots gates explicit-sync commits on fence availability; the renderer/KMS
  // waits for completion. An extra completion gate fixes bursty NVIDIA frame
  // pacing, but throttles Intel scanout and GPU boosting. Retain that extra gate
  // for non-Intel or unidentified renderers; i915/xe use wlroots' availability
  // gate and the acquire fences propagated to rendering and scanout.
  class SyncobjAcquireBarrier {
  public:
    explicit SyncobjAcquireBarrier(wlr_compositor* compositor);
    ~SyncobjAcquireBarrier();

    SyncobjAcquireBarrier(const SyncobjAcquireBarrier&) = delete;
    SyncobjAcquireBarrier& operator=(const SyncobjAcquireBarrier&) = delete;

  private:
    static void onNewSurface(wl_listener* listener, void* data);

    wl_listener m_newSurface{};
  };

} // namespace umbriel
