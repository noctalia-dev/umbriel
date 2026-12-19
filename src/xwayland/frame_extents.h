#pragma once

#include "xwayland/xwayland_extents.h"

#include <cstdint>
#include <memory>
#include <unordered_map>
#include <wayland-server-core.h>
#include <xcb/xcb.h>

struct wlr_xwayland;
struct wlr_xwayland_surface;
struct xcb_connection_t;

namespace umbriel {

  // Reads _GTK_FRAME_EXTENTS on the existing window-manager connection. Requests and replies stay asynchronous so an
  // X client cannot stall the Wayland event loop, and no extra X connection keeps the lazy server alive.
  class XwaylandFrameExtentsTracker {
  public:
    explicit XwaylandFrameExtentsTracker(wl_display* display);
    ~XwaylandFrameExtentsTracker();

    XwaylandFrameExtentsTracker(const XwaylandFrameExtentsTracker&) = delete;
    XwaylandFrameExtentsTracker& operator=(const XwaylandFrameExtentsTracker&) = delete;

    void start(wlr_xwayland* xwayland, xcb_atom_t gtkFrameExtentsAtom);
    void stop();
    void add(wlr_xwayland_surface* surface);
    void remove(wlr_xwayland_surface* surface);
    [[nodiscard]] bool handleEvent(xcb_generic_event_t* event);
    XwaylandFrameExtents extents(const wlr_xwayland_surface* surface) const;
    wl_signal* changed() { return &m_changed; }

  private:
    struct Surface;
    static int onTimer(void* data);
    void poll();
    void request(Surface& surface);
    void discard(Surface& surface);
    void notify(uint32_t window);
    void arm();
    void wakeWindowManager();

    wlr_xwayland* m_xwayland = nullptr;
    xcb_connection_t* m_connection = nullptr;
    wl_event_source* m_timer = nullptr;
    xcb_atom_t m_atom = XCB_ATOM_NONE;
    uint32_t m_wakeupWindow = 0;
    std::unordered_map<uint32_t, std::unique_ptr<Surface>> m_surfaces;
    wl_signal m_changed{};
  };

} // namespace umbriel
