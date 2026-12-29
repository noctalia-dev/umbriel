#include "xwayland/frame_extents.h"

#include "wlr.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>

namespace umbriel {

  namespace {
    int clampCardinal(uint32_t value) {
      return static_cast<int>(std::min<uint32_t>(value, static_cast<uint32_t>(std::numeric_limits<int>::max())));
    }
  } // namespace

  XwaylandFrameExtentsTracker::XwaylandFrameExtentsTracker() { wl_signal_init(&m_changed); }

  void XwaylandFrameExtentsTracker::start(wlr_xwayland* xwayland, xcb_atom_t gtkFrameExtentsAtom) {
    stop();
    m_connection = wlr_xwayland_get_xwm_connection(xwayland);
    m_atom = gtkFrameExtentsAtom;
  }

  void XwaylandFrameExtentsTracker::stop() {
    m_connection = nullptr;
    m_atom = XCB_ATOM_NONE;
    m_surfaces.clear();
  }

  void XwaylandFrameExtentsTracker::add(wlr_xwayland_surface* xsurface) {
    m_surfaces.insert_or_assign(xsurface->window_id, Surface{xsurface, read(xsurface->window_id)});
  }

  void XwaylandFrameExtentsTracker::remove(wlr_xwayland_surface* xsurface) { m_surfaces.erase(xsurface->window_id); }

  XwaylandFrameExtents XwaylandFrameExtentsTracker::extents(const wlr_xwayland_surface* xsurface) const {
    if (xsurface == nullptr) {
      return {};
    }
    const auto found = m_surfaces.find(xsurface->window_id);
    return found != m_surfaces.end() ? found->second.extents : XwaylandFrameExtents{};
  }

  XwaylandFrameExtents XwaylandFrameExtentsTracker::read(uint32_t window) const {
    if (m_connection == nullptr || m_atom == XCB_ATOM_NONE) {
      return {};
    }
    const auto cookie = xcb_get_property(m_connection, 0, window, m_atom, XCB_ATOM_CARDINAL, 0, 4);
    const std::unique_ptr<xcb_get_property_reply_t, decltype(&std::free)> reply{
        xcb_get_property_reply(m_connection, cookie, nullptr),
        std::free,
    };
    std::array<uint32_t, 4> values{};
    if (reply == nullptr
        || reply->type != XCB_ATOM_CARDINAL
        || reply->format != 32
        || xcb_get_property_value_length(reply.get()) < static_cast<int>(sizeof(values))) {
      return {};
    }
    std::memcpy(values.data(), xcb_get_property_value(reply.get()), sizeof(values));
    return {
        .left = clampCardinal(values[0]),
        .right = clampCardinal(values[1]),
        .top = clampCardinal(values[2]),
        .bottom = clampCardinal(values[3]),
    };
  }

  void XwaylandFrameExtentsTracker::handleEvent(const xcb_generic_event_t* event) {
    if (m_atom == XCB_ATOM_NONE || (event->response_type & 0x7f) != XCB_PROPERTY_NOTIFY) {
      return;
    }
    const auto* property = reinterpret_cast<const xcb_property_notify_event_t*>(event);
    if (property->atom != m_atom) {
      return;
    }
    const auto found = m_surfaces.find(property->window);
    if (found == m_surfaces.end()) {
      return;
    }
    Surface& surface = found->second;
    const XwaylandFrameExtents next = read(property->window);
    if (surface.extents == next) {
      return;
    }
    surface.extents = next;
    if (surface.xsurface->surface != nullptr) {
      wl_signal_emit_mutable(&m_changed, surface.xsurface->surface);
    }
  }

} // namespace umbriel
