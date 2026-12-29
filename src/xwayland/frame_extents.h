#pragma once

#include "xwayland/xwayland_extents.h"

#include <cstdint>
#include <unordered_map>
#include <wayland-server-core.h>
#include <xcb/xcb.h>

struct wlr_xwayland;
struct wlr_xwayland_surface;

namespace umbriel {

  class XwaylandFrameExtentsTracker {
  public:
    XwaylandFrameExtentsTracker();

    XwaylandFrameExtentsTracker(const XwaylandFrameExtentsTracker&) = delete;
    XwaylandFrameExtentsTracker& operator=(const XwaylandFrameExtentsTracker&) = delete;

    void start(wlr_xwayland* xwayland, xcb_atom_t gtkFrameExtentsAtom);
    void stop();
    void add(wlr_xwayland_surface* surface);
    void remove(wlr_xwayland_surface* surface);
    void handleEvent(const xcb_generic_event_t* event);
    XwaylandFrameExtents extents(const wlr_xwayland_surface* surface) const;
    wl_signal* changed() { return &m_changed; }

  private:
    struct Surface {
      wlr_xwayland_surface* xsurface;
      XwaylandFrameExtents extents;
    };

    XwaylandFrameExtents read(uint32_t window) const;

    xcb_connection_t* m_connection = nullptr;
    xcb_atom_t m_atom = XCB_ATOM_NONE;
    std::unordered_map<uint32_t, Surface> m_surfaces;
    wl_signal m_changed{};
  };

} // namespace umbriel
