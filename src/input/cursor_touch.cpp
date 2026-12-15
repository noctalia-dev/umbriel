#include "core/log.h"
#include "input/cursor.h"
#include "input/cursor_internal.h"
#include "input/input_capture.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "lock/session_lock.h"
#include "output/output.h"
#include "overview/overview.h"
#include "server/server.h"
#include "server/touch_devices.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <linux/input-event-codes.h>

namespace umbriel {

  namespace {
    constexpr Logger kLog("cursor");
  } // namespace

  using cursor_detail::isXdgPopupSurface;
  using cursor_detail::overviewPassthroughLayer;
  using cursor_detail::surfaceLocalCoordinates;
  using cursor_detail::tabBarHitAt;

  void Cursor::onTouchDown(wl_listener* listener, void* data) {
    Cursor* self;
    self = wl_container_of(listener, self, m_touchDown);
    self->handleTouchDown(data);
  }

  void Cursor::onTouchUp(wl_listener* listener, void* data) {
    Cursor* self;
    self = wl_container_of(listener, self, m_touchUp);
    self->handleTouchUp(data);
  }

  void Cursor::onTouchMotion(wl_listener* listener, void* data) {
    Cursor* self;
    self = wl_container_of(listener, self, m_touchMotion);
    self->handleTouchMotion(data);
  }

  void Cursor::onTouchCancel(wl_listener* listener, void* data) {
    Cursor* self;
    self = wl_container_of(listener, self, m_touchCancel);
    self->handleTouchCancel(data);
  }

  void Cursor::onTouchFrame(wl_listener* listener, void* /*data*/) {
    Cursor* self;
    self = wl_container_of(listener, self, m_touchFrame);
    self->handleTouchFrame();
  }

  void Cursor::handleTouchDown(void* data) {
    if (InputCapture* capture = m_server->inputCapture(); capture != nullptr) {
      capture->suspend();
    }
    auto* event = static_cast<wlr_touch_down_event*>(data);
    m_server->notifyInputActivity();
    m_server->cancelModifierTap();
    m_server->touchDevices().remap();
    if (config().input.cursor.hideOnTouch) {
      hideCursor();
    }

    double lx = 0;
    double ly = 0;
    wlr_cursor_absolute_to_layout_coords(m_cursor, &event->touch->base, event->x, event->y, &lx, &ly);

    double sx = 0;
    double sy = 0;
    wlr_surface* surface = nullptr;
    LayerSurface* layer = nullptr;
    View* view = m_server->viewAt(lx, ly, &surface, &sx, &sy, &layer);

    // A tap in overview activates like a left click; panels keep their touch.
    if (Overview* overview = m_server->overview();
        overview != nullptr && overview->active() && !m_server->sessionLocked() && !overviewPassthroughLayer(layer)) {
      if (overview->interactive()) {
        overview->handleButton(BTN_LEFT, true, lx, ly, event->time_msec);
        overview->handleButton(BTN_LEFT, false, lx, ly, event->time_msec);
      }
      return;
    }

    if (!m_server->sessionLocked() && m_server->exclusiveKeyboardLayer() == nullptr) {
      // A tap on a tab bar selects that tab, as a left click does.
      if (const std::optional<TabHit> hit = tabBarHitAt(*m_server, lx, ly, surface, view, layer)) {
        if (hit->part != TabBarPart::Tab) {
          Workspace* home = hit->tab->workspace();
          if (View* target = home != nullptr
                  ? home->tabs().cycleFrom(hit->tab, hit->part == TabBarPart::PreviousTab ? -1 : 1)
                  : nullptr) {
            m_server->focusView(target, FocusReason::PointerPress);
          }
        } else {
          m_server->focusView(hit->tab, FocusReason::PointerPress);
        }
        return;
      }
    }

    // Clients that never bound wl_touch (kitty, many toolkits) would drop the
    // touch on the floor: deliver it as a left-button drag instead, as the
    // stylus does for clients without tablet-v2. One emulated finger at a time.
    if (surface != nullptr && !m_touchEmulatedId && !wlr_surface_accepts_touch(surface, m_server->seat()->wlr())) {
      m_touchEmulatedId = event->touch_id;
      const double oldX = m_cursor->x;
      const double oldY = m_cursor->y;
      wlr_cursor_warp_absolute(m_cursor, &event->touch->base, event->x, event->y);
      processMotion(event->time_msec, oldX, oldY);
      wlr_seat_pointer_notify_frame(m_server->seat()->wlr());
      // The press shows the cursor: a hidden cursor holds no pointer focus, and the drag needs it. Release hides it.
      processButton(&m_touchEmulatedId, event->time_msec, BTN_LEFT, WL_POINTER_BUTTON_STATE_PRESSED);
      wlr_seat_pointer_notify_frame(m_server->seat()->wlr());
      return;
    }

    if (surface != nullptr) {
      // Focus the touched view (click-to-focus equivalent).
      if (!m_server->sessionLocked() && m_server->exclusiveKeyboardLayer() == nullptr) {
        if (layer != nullptr) {
          if (!isXdgPopupSurface(surface)) {
            layer->focus();
          }
        } else if (view != nullptr && !isXdgPopupSurface(surface)) {
          m_server->focusView(view, FocusReason::PointerPress);
        }
      }
      wlr_seat_touch_notify_down(m_server->seat()->wlr(), surface, event->time_msec, event->touch_id, sx, sy);
    }
  }

  void Cursor::handleTouchUp(void* data) {
    auto* event = static_cast<wlr_touch_up_event*>(data);
    m_server->notifyIdleActivity();
    if (m_touchEmulatedId && *m_touchEmulatedId == event->touch_id) {
      m_touchEmulatedId.reset();
      processButton(&m_touchEmulatedId, event->time_msec, BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
      wlr_seat_pointer_notify_frame(m_server->seat()->wlr());
      if (config().input.cursor.hideOnTouch) {
        hideCursor();
      }
      return;
    }
    wlr_seat_touch_notify_up(m_server->seat()->wlr(), event->time_msec, event->touch_id);
  }

  void Cursor::handleTouchMotion(void* data) {
    auto* event = static_cast<wlr_touch_motion_event*>(data);
    m_server->notifyInputActivity();
    if (m_touchEmulatedId && *m_touchEmulatedId == event->touch_id) {
      const double oldX = m_cursor->x;
      const double oldY = m_cursor->y;
      wlr_cursor_warp_absolute(m_cursor, &event->touch->base, event->x, event->y);
      processMotion(event->time_msec, oldX, oldY);
      wlr_seat_pointer_notify_frame(m_server->seat()->wlr());
      return;
    }

    wlr_seat* seat = m_server->seat()->wlr();
    wlr_touch_point* point = wlr_seat_touch_get_point(seat, event->touch_id);
    if (point == nullptr) {
      kLog.warn("touch motion id={} has no active seat point", event->touch_id);
      return;
    }
    if (point->surface == nullptr) {
      kLog.warn("touch motion id={} has no target surface", event->touch_id);
      return;
    }

    double lx = 0;
    double ly = 0;
    wlr_cursor_absolute_to_layout_coords(m_cursor, &event->touch->base, event->x, event->y, &lx, &ly);

    double sx = 0;
    double sy = 0;
    if (!surfaceLocalCoordinates(m_server->scene(), point->surface, surfaceScale(point->surface), lx, ly, &sx, &sy)) {
      kLog.warn(
          "touch motion id={} could not map target surface {} at layout=({}, {})", event->touch_id,
          static_cast<void*>(point->surface), lx, ly
      );
      return;
    }
    wlr_seat_touch_notify_motion(seat, event->time_msec, event->touch_id, sx, sy);
  }

  void Cursor::handleTouchCancel(void* data) {
    auto* event = static_cast<wlr_touch_cancel_event*>(data);
    m_server->notifyIdleActivity();
    if (m_touchEmulatedId && *m_touchEmulatedId == event->touch_id) {
      m_touchEmulatedId.reset();
      processButton(&m_touchEmulatedId, event->time_msec, BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
      wlr_seat_pointer_notify_frame(m_server->seat()->wlr());
      if (config().input.cursor.hideOnTouch) {
        hideCursor();
      }
      return;
    }

    wlr_seat* seat = m_server->seat()->wlr();
    wlr_touch_point* point = wlr_seat_touch_get_point(seat, event->touch_id);
    if (point != nullptr && point->client != nullptr) {
      wlr_seat_touch_notify_cancel(seat, point->client);
    }
  }

  void Cursor::handleTouchFrame() { wlr_seat_touch_notify_frame(m_server->seat()->wlr()); }

} // namespace umbriel
