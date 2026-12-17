#pragma once

#include <cstdint>
#include <wayland-server-core.h>

struct wlr_compositor;
struct wlr_surface;

namespace umbriel {

  // Wait for GPU completion before composing or pacing a client via frame callbacks. Callback-free
  // direct scanout can run one buffer ahead: waiting on the current buffer there serializes reuse of
  // the few swapchain images not held by KMS, while not waiting at all drops GPU-bound mailbox frames.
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
