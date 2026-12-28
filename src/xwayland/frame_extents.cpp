#include "xwayland/frame_extents.h"

#include "core/log.h"
#include "wlr.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>
#include <xcb/xcbext.h>

namespace umbriel {

  namespace {
    constexpr Logger kLog("xwayland");
    constexpr auto kReplyTimeout = std::chrono::seconds(2);

    int clampCardinal(uint32_t value) {
      return static_cast<int>(std::min<uint32_t>(value, static_cast<uint32_t>(std::numeric_limits<int>::max())));
    }
  } // namespace

  struct XwaylandFrameExtentsTracker::Surface {
    explicit Surface(wlr_xwayland_surface* xsurface) : xsurface(xsurface) {}

    wlr_xwayland_surface* xsurface;
    XwaylandFrameExtents extents;
    uint32_t cookie = 0;
    std::chrono::steady_clock::time_point requested;
  };

  XwaylandFrameExtentsTracker::XwaylandFrameExtentsTracker(wl_display* display) {
    wl_signal_init(&m_changed);
    m_timer = wl_event_loop_add_timer(wl_display_get_event_loop(display), onTimer, this);
  }

  XwaylandFrameExtentsTracker::~XwaylandFrameExtentsTracker() {
    stop();
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
    }
  }

  void XwaylandFrameExtentsTracker::start(wlr_xwayland* xwayland, xcb_atom_t gtkFrameExtentsAtom) {
    stop();
    m_xwayland = xwayland;
    m_connection = wlr_xwayland_get_xwm_connection(xwayland);
    m_atom = gtkFrameExtentsAtom;
    if (m_connection == nullptr || m_timer == nullptr || m_atom == XCB_ATOM_NONE) {
      m_connection = nullptr;
      m_atom = XCB_ATOM_NONE;
      return;
    }
    const xcb_screen_iterator_t screens = xcb_setup_roots_iterator(xcb_get_setup(m_connection));
    if (screens.rem == 0) {
      m_connection = nullptr;
      m_atom = XCB_ATOM_NONE;
      return;
    }
    m_wakeupWindow = xcb_generate_id(m_connection);
    xcb_create_window(
        m_connection, 0, m_wakeupWindow, screens.data->root, -1, -1, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_ONLY,
        XCB_COPY_FROM_PARENT, 0, nullptr
    );
    xcb_flush(m_connection);
  }

  void XwaylandFrameExtentsTracker::stop() {
    if (m_timer != nullptr) {
      wl_event_source_timer_update(m_timer, 0);
    }
    // The XWM may already have disconnected. Never dereference a saved connection during lazy-server teardown.
    m_connection = nullptr;
    m_xwayland = nullptr;
    m_atom = XCB_ATOM_NONE;
    m_wakeupWindow = 0;
    m_surfaces.clear();
  }

  void XwaylandFrameExtentsTracker::add(wlr_xwayland_surface* xsurface) {
    auto surface = std::make_unique<Surface>(xsurface);
    if (m_connection != nullptr && m_atom != XCB_ATOM_NONE) {
      request(*surface);
    }
    m_surfaces.insert_or_assign(xsurface->window_id, std::move(surface));
  }

  void XwaylandFrameExtentsTracker::remove(wlr_xwayland_surface* xsurface) {
    const auto found = m_surfaces.find(xsurface->window_id);
    if (found == m_surfaces.end()) {
      return;
    }
    if (m_connection != nullptr && wlr_xwayland_get_xwm_connection(m_xwayland) == m_connection) {
      discard(*found->second);
    }
    m_surfaces.erase(found);
  }

  XwaylandFrameExtents XwaylandFrameExtentsTracker::extents(const wlr_xwayland_surface* xsurface) const {
    if (xsurface == nullptr) {
      return {};
    }
    const auto found = m_surfaces.find(xsurface->window_id);
    if (found == m_surfaces.end()) {
      return {};
    }
    return found->second->extents;
  }

  void XwaylandFrameExtentsTracker::discard(Surface& surface) {
    if (surface.cookie != 0) {
      xcb_discard_reply(m_connection, surface.cookie);
      surface.cookie = 0;
    }
  }

  void XwaylandFrameExtentsTracker::request(Surface& surface) {
    discard(surface);
    surface.cookie =
        xcb_get_property(m_connection, 0, surface.xsurface->window_id, m_atom, XCB_ATOM_CARDINAL, 0, 4).sequence;
    surface.requested = std::chrono::steady_clock::now();
    xcb_flush(m_connection);
    arm();
  }

  void XwaylandFrameExtentsTracker::notify(uint32_t window) {
    const auto found = m_surfaces.find(window);
    if (found != m_surfaces.end() && found->second->xsurface->surface != nullptr) {
      wl_signal_emit_mutable(&m_changed, found->second->xsurface->surface);
    }
  }

  bool XwaylandFrameExtentsTracker::handleEvent(xcb_generic_event_t* event) {
    const uint8_t type = event->response_type & 0x7f;
    if (type == XCB_CREATE_NOTIFY
        && m_wakeupWindow != 0
        && reinterpret_cast<const xcb_create_notify_event_t*>(event)->window == m_wakeupWindow) {
      return true;
    }
    if (type == XCB_CLIENT_MESSAGE) {
      const auto* message = reinterpret_cast<const xcb_client_message_event_t*>(event);
      if (m_wakeupWindow != 0 && message->window == m_wakeupWindow) {
        return true;
      }
    }
    if (m_atom == XCB_ATOM_NONE || type != XCB_PROPERTY_NOTIFY) {
      return false;
    }
    const auto* property = reinterpret_cast<const xcb_property_notify_event_t*>(event);
    if (property->atom != m_atom) {
      return false;
    }
    const auto found = m_surfaces.find(property->window);
    if (found == m_surfaces.end()) {
      return false;
    }
    Surface& surface = *found->second;
    if (property->state == XCB_PROPERTY_DELETE) {
      discard(surface);
      if (!surface.extents.empty()) {
        surface.extents = {};
        notify(property->window);
      }
    } else {
      request(surface);
    }
    // Never swallow XCB_PROPERTY_NOTIFY so wlroots XWM sees every property transition.
    return false;
  }

  void XwaylandFrameExtentsTracker::arm() {
    if (m_timer != nullptr && m_connection != nullptr) {
      wl_event_source_timer_update(m_timer, 1);
    }
  }

  void XwaylandFrameExtentsTracker::wakeWindowManager() {
    // Polling replies can move unrelated events from the socket into libxcb's queue. Give wlroots a fresh readable
    // event so its XWM dispatches that queue even when no other X client sends anything afterwards.
    xcb_client_message_event_t wake{};
    wake.response_type = XCB_CLIENT_MESSAGE;
    wake.format = 32;
    wake.window = m_wakeupWindow;
    xcb_send_event(m_connection, 0, m_wakeupWindow, XCB_EVENT_MASK_NO_EVENT, reinterpret_cast<const char*>(&wake));
    xcb_flush(m_connection);
  }

  int XwaylandFrameExtentsTracker::onTimer(void* data) {
    static_cast<XwaylandFrameExtentsTracker*>(data)->poll();
    return 0;
  }

  void XwaylandFrameExtentsTracker::poll() {
    if (m_connection == nullptr || wlr_xwayland_get_xwm_connection(m_xwayland) != m_connection) {
      stop();
      return;
    }
    std::vector<uint32_t> changed;
    const auto now = std::chrono::steady_clock::now();
    if (xcb_connection_has_error(m_connection) != 0) {
      for (auto& [window, surface] : m_surfaces) {
        surface->cookie = 0;
      }
      return;
    }
    for (auto& [window, ptr] : m_surfaces) {
      Surface& surface = *ptr;
      if (surface.cookie == 0) {
        continue;
      }
      if (now - surface.requested >= kReplyTimeout) {
        discard(surface);
        kLog.warn("timed out reading _GTK_FRAME_EXTENTS for window {}", window);
        continue;
      }
      void* reply = nullptr;
      xcb_generic_error_t* error = nullptr;
      if (xcb_poll_for_reply(m_connection, surface.cookie, &reply, &error) == 0) {
        continue;
      }
      surface.cookie = 0;
      const auto* prop = static_cast<xcb_get_property_reply_t*>(reply);
      if (prop != nullptr && error == nullptr) {
        XwaylandFrameExtents next{};
        if (prop->type == XCB_ATOM_CARDINAL
            && prop->format == 32
            && xcb_get_property_value_length(prop) >= static_cast<int>(4 * sizeof(uint32_t))) {
          std::array<uint32_t, 4> values{};
          std::memcpy(values.data(), xcb_get_property_value(prop), values.size() * sizeof(uint32_t));
          next = {
              .left = clampCardinal(values[0]),
              .right = clampCardinal(values[1]),
              .top = clampCardinal(values[2]),
              .bottom = clampCardinal(values[3]),
          };
        }
        if (next != surface.extents) {
          surface.extents = next;
          changed.push_back(window);
        }
      }
      std::free(reply);
      std::free(error);
    }
    wakeWindowManager();
    bool pending = false;
    for (const auto& [window, surface] : m_surfaces) {
      pending |= surface->cookie != 0;
    }
    if (pending) {
      arm();
    }
    for (uint32_t window : changed) {
      notify(window);
    }
  }

} // namespace umbriel
