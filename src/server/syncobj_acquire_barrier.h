#pragma once

#include <cstdint>
#include <wayland-server-core.h>

struct wlr_compositor;
struct wlr_surface;

namespace umbriel {

  // Composition waits for the current buffer. Direct scanout can run one buffer ahead to avoid
  // serializing reuse of the few swapchain images not held by KMS. Frame callbacks select the
  // pacing policy only when no acquire waits are outstanding.
  class SyncobjAcquireBarrier {
  public:
    explicit SyncobjAcquireBarrier(wlr_compositor* compositor);
    ~SyncobjAcquireBarrier();

    SyncobjAcquireBarrier(const SyncobjAcquireBarrier&) = delete;
    SyncobjAcquireBarrier& operator=(const SyncobjAcquireBarrier&) = delete;

    static bool holds(wlr_surface* surface, uint32_t seq);

  private:
    static void onNewSurface(wl_listener* listener, void* data);

    wl_listener m_newSurface{};
  };

} // namespace umbriel
