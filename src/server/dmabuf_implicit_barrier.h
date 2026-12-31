#pragma once

#include <wayland-server-core.h>

struct wlr_compositor;

namespace umbriel {

  // Wait for implicit DMA-BUF writers before composition. Direct scanout can pipeline one buffer
  // unless the renderer would ignore its fences on a transition back to composition.
  class DmabufImplicitBarrier {
  public:
    explicit DmabufImplicitBarrier(wlr_compositor* compositor);
    ~DmabufImplicitBarrier();

    DmabufImplicitBarrier(const DmabufImplicitBarrier&) = delete;
    DmabufImplicitBarrier& operator=(const DmabufImplicitBarrier&) = delete;

  private:
    static void onNewSurface(wl_listener* listener, void* data);

    wl_listener m_newSurface{};
  };

} // namespace umbriel
