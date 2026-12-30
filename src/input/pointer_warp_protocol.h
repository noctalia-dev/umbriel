#pragma once

struct wl_display;
struct wl_global;

namespace umbriel {
  class Cursor;

  // wp_pointer_warp_v1: lets a client move the pointer within its own surface.
  class PointerWarpProtocol {
  public:
    PointerWarpProtocol(wl_display* display, Cursor& cursor);
    ~PointerWarpProtocol();

    PointerWarpProtocol(const PointerWarpProtocol&) = delete;
    PointerWarpProtocol& operator=(const PointerWarpProtocol&) = delete;

  private:
    wl_global* m_global = nullptr;
  };
} // namespace umbriel
