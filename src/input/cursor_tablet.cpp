#include "input/cursor.h"
#include "input/cursor_internal.h"
#include "input/event_time.h"
#include "input/input_capture.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "output/output.h"
#include "overview/overview.h"
#include "server/server.h"
#include "server/tablet_devices.h"
#include "view/view.h"
#include "wlr.h"

#include <linux/input-event-codes.h>

namespace umbriel {

  using cursor_detail::isXdgPopupSurface;
  using cursor_detail::surfaceLocalCoordinates;

  void Cursor::onTabletToolAxis(wl_listener* listener, void* data) {
    Cursor* self;
    self = wl_container_of(listener, self, m_tabletToolAxis);
    self->handleTabletToolAxis(data);
  }

  void Cursor::onTabletToolProximity(wl_listener* listener, void* data) {
    Cursor* self;
    self = wl_container_of(listener, self, m_tabletToolProximity);
    self->handleTabletToolProximity(data);
  }

  void Cursor::onTabletToolTip(wl_listener* listener, void* data) {
    Cursor* self;
    self = wl_container_of(listener, self, m_tabletToolTip);
    self->handleTabletToolTip(data);
  }

  void Cursor::onTabletToolButton(wl_listener* listener, void* data) {
    Cursor* self;
    self = wl_container_of(listener, self, m_tabletToolButton);
    self->handleTabletToolButton(data);
  }

  void Cursor::onToolDestroy(wl_listener* listener, void* /*data*/) {
    TabletToolState* watch;
    watch = wl_container_of(listener, watch, destroy);
    Cursor* cursor = watch->cursor;
    cursor->m_server->bindings().pendingReleases().forgetSource(watch->tool);
    if (watch->emulating && watch->tipDown) {
      cursor->processButton(watch->tool, monotonicMsec(), BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
      wlr_seat_pointer_notify_frame(cursor->m_server->seat()->wlr());
    }
    cursor->forgetSwitcherPresses(watch->tool);
    // Removal ends proximity even if an implicit grab would defer a normal proximity-out.
    wlr_tablet_tool_v2_end_grab(watch->v2);
    wlr_send_tablet_v2_tablet_tool_proximity_out(watch->v2);
    if (watch->inProximity) {
      cursor->m_server->focus().notePointerHover(nullptr);
    }
    wl_list_remove(&watch->destroy.link);
    wl_list_remove(&watch->setCursor.link);
    std::erase_if(cursor->m_tools, [watch](const std::unique_ptr<TabletToolState>& entry) {
      return entry.get() == watch;
    });
  }

  void Cursor::onToolSetCursor(wl_listener* listener, void* data) {
    TabletToolState* watch;
    watch = wl_container_of(listener, watch, setCursor);
    auto* event = static_cast<wlr_tablet_v2_event_cursor*>(data);
    if (watch->cursor->compositorOwnsCursor()) {
      return;
    }
    if (watch->v2->focused_surface == nullptr
        || event->seat_client == nullptr
        || wl_resource_get_client(watch->v2->focused_surface->resource) != event->seat_client->client) {
      return;
    }
    watch->cursor->setCursorSurface(event->surface, event->hotspot_x, event->hotspot_y, event->seat_client->client);
  }

  Cursor::TabletToolState* Cursor::toolState(wlr_tablet_tool* tool) {
    for (const auto& entry : m_tools) {
      if (entry->tool == tool) {
        return entry.get();
      }
    }
    auto state = std::make_unique<TabletToolState>();
    state->cursor = this;
    state->tool = tool;
    // Finish the interaction before wlroots sends removed and destroys the protocol tool.
    state->destroy.notify = onToolDestroy;
    wl_signal_add(&tool->events.destroy, &state->destroy);
    state->v2 = wlr_tablet_tool_create(m_server->tabletManager(), m_server->seat()->wlr(), tool);
    state->setCursor.notify = onToolSetCursor;
    wl_signal_add(&state->v2->events.set_cursor, &state->setCursor);
    m_tools.push_back(std::move(state));
    return m_tools.back().get();
  }

  void Cursor::setToolEmulating(TabletToolState* state, bool emulating) {
    if (state->emulating == emulating) {
      return;
    }
    if (emulating) {
      // Native → emulating: end the client's stroke cleanly.
      if (state->v2->focused_surface != nullptr) {
        wlr_tablet_v2_tablet_tool_notify_proximity_out(state->v2);
      }
    } else {
      // Emulating → native: the surface must never receive doubled pointer and
      // tablet input for the same stroke.
      clearPointerFocusOverridingGrab();
    }
    state->emulating = emulating;
  }

  void Cursor::processTabletMotion(
      uint32_t timeMsec, TabletToolState* state, wlr_tablet* tablet, const wlr_tablet_tool_axis_event* axis
  ) {
    const bool locked = refreshPointerLock();
    const double oldX = m_cursor->x;
    const double oldY = m_cursor->y;
    m_server->tabletDevices().remap();
    const bool relative =
        state->tool->type == WLR_TABLET_TOOL_TYPE_MOUSE || state->tool->type == WLR_TABLET_TOOL_TYPE_LENS;
    double lx = 0;
    double ly = 0;
    if (locked) {
      // Map the tool without moving the locked pointer, including on proximity-in.
      wlr_cursor_absolute_to_layout_coords(m_cursor, &tablet->base, state->x, state->y, &lx, &ly);
    } else {
      if (relative && axis != nullptr) {
        wlr_cursor_move(m_cursor, &tablet->base, axis->dx, axis->dy);
      } else {
        wlr_cursor_warp_absolute(m_cursor, &tablet->base, state->x, state->y);
      }
      lx = m_cursor->x;
      ly = m_cursor->y;
    }

    wlr_tablet_v2_tablet* v2tablet = m_server->tabletDevices().v2From(tablet);
    wlr_seat* seat = m_server->seat()->wlr();
    // Emulation wholesale: no tablet-v2 handle for this device, or a compositor state (overview, grab, lock, drag) that
    // must see a plain pointer. A stroke already being emulated stays emulated for its whole tip-down so a mid-stroke
    // bind of tablet-v2 cannot split it.
    const bool emulate = v2tablet == nullptr
        || m_server->overview()->active()
        || !isPassthrough()
        || m_server->lock().active()
        || seat->drag != nullptr
        || (state->emulating && state->tipDown);

    // A native stroke stays with its grab even if a pointer lock starts mid-stroke.
    if (!emulate
        && state->v2->focused_surface != nullptr
        && (state->tipDown || wlr_tablet_tool_v2_has_implicit_grab(state->v2))) {
      double sx = 0;
      double sy = 0;
      wlr_surface* focused = state->v2->focused_surface;
      surfaceLocalCoordinates(m_server->scene(), focused, surfaceScale(focused), lx, ly, &sx, &sy);
      wlr_tablet_v2_tablet_tool_notify_motion(state->v2, sx, sy);
      forwardEffectPointer();
      return;
    }

    if (locked) {
      setToolEmulating(state, true);
      if (relative) {
        if (axis != nullptr && (axis->dx != 0 || axis->dy != 0)) {
          rememberHintBeforeRelativeMotion();
          sendRelativeMotion(timeMsec, axis->dx, axis->dy, axis->dx, axis->dy);
        }
      } else if (axis == nullptr || (axis->updated_axes & (WLR_TABLET_TOOL_AXIS_X | WLR_TABLET_TOOL_AXIS_Y)) != 0) {
        sendLockedAbsoluteMotion(&tablet->base, timeMsec, lx, ly);
      }
      return;
    }
    if (emulate) {
      setToolEmulating(state, true);
      processMotion(timeMsec, oldX, oldY);
      wlr_seat_pointer_notify_frame(seat);
      return;
    }

    double sx = 0;
    double sy = 0;
    wlr_surface* surface = nullptr;
    LayerSurface* layer = nullptr;
    View* view = m_server->focus().viewAt(lx, ly, &surface, &sx, &sy, &layer);
    if (surface == nullptr || !wlr_surface_accepts_tablet_v2(surface, v2tablet)) {
      setToolEmulating(state, true);
      processMotion(timeMsec, oldX, oldY);
      wlr_seat_pointer_notify_frame(seat);
      return;
    }

    // Native hover.
    m_server->focus().notePointerHover(view);
    setToolEmulating(state, false);
    updatePointerOutput();
    if (config().input.focus.followsMouseEnabled() && layer == nullptr && view != nullptr && view->mapped()) {
      view = hoverFocus(view, &surface, &sx, &sy, &layer, oldX, oldY);
      if (surface == nullptr) {
        setToolEmulating(state, true);
        processMotion(timeMsec, oldX, oldY);
        wlr_seat_pointer_notify_frame(seat);
        return;
      }
    }
    wlr_tablet_v2_tablet_tool_notify_proximity_in(state->v2, v2tablet, surface);
    wlr_tablet_v2_tablet_tool_notify_motion(state->v2, sx, sy);
    forwardEffectPointer();
  }

  void Cursor::handleTabletToolAxis(void* data) {
    if (InputCapture* capture = m_server->inputCapture(); capture != nullptr) {
      capture->suspend();
    }
    auto* event = static_cast<wlr_tablet_tool_axis_event*>(data);
    noteActivity();
    m_server->notifyInputActivity();
    TabletToolState* state = toolState(event->tool);
    if ((event->updated_axes & WLR_TABLET_TOOL_AXIS_X) != 0) {
      state->x = event->x;
    }
    if ((event->updated_axes & WLR_TABLET_TOOL_AXIS_Y) != 0) {
      state->y = event->y;
    }
    processTabletMotion(event->time_msec, state, event->tablet, event);
    if (state->emulating) {
      return;
    }
    if ((event->updated_axes & WLR_TABLET_TOOL_AXIS_PRESSURE) != 0) {
      wlr_tablet_v2_tablet_tool_notify_pressure(state->v2, event->pressure);
    }
    if ((event->updated_axes & WLR_TABLET_TOOL_AXIS_TILT_X) != 0) {
      state->tiltX = event->tilt_x;
    }
    if ((event->updated_axes & WLR_TABLET_TOOL_AXIS_TILT_Y) != 0) {
      state->tiltY = event->tilt_y;
    }
    if ((event->updated_axes & (WLR_TABLET_TOOL_AXIS_TILT_X | WLR_TABLET_TOOL_AXIS_TILT_Y)) != 0) {
      wlr_tablet_v2_tablet_tool_notify_tilt(state->v2, state->tiltX, state->tiltY);
    }
    if ((event->updated_axes & WLR_TABLET_TOOL_AXIS_DISTANCE) != 0) {
      wlr_tablet_v2_tablet_tool_notify_distance(state->v2, event->distance);
    }
  }

  void Cursor::handleTabletToolProximity(void* data) {
    if (InputCapture* capture = m_server->inputCapture(); capture != nullptr) {
      capture->suspend();
    }
    auto* event = static_cast<wlr_tablet_tool_proximity_event*>(data);
    noteActivity();
    if (event->state == WLR_TABLET_TOOL_PROXIMITY_IN) {
      m_server->notifyInputActivity();
    } else {
      m_server->notifyIdleActivity();
    }
    if (event->state == WLR_TABLET_TOOL_PROXIMITY_IN) {
      TabletToolState* state = toolState(event->tool);
      state->inProximity = true;
      state->x = event->x;
      state->y = event->y;
      processTabletMotion(event->time_msec, state, event->tablet, nullptr);
      return;
    }
    // Proximity out: look up without creating; an unknown tool never produced events.
    TabletToolState* state = nullptr;
    for (const auto& entry : m_tools) {
      if (entry->tool == event->tool) {
        state = entry.get();
        break;
      }
    }
    if (state == nullptr) {
      return;
    }
    // Release a tip that was left down through emulation.
    if (state->emulating && state->tipDown) {
      processButton(state->tool, event->time_msec, BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
      wlr_seat_pointer_notify_frame(m_server->seat()->wlr());
    }
    if (!state->emulating && state->v2->focused_surface != nullptr) {
      wlr_tablet_v2_tablet_tool_notify_proximity_out(state->v2);
    }
    state->tipDown = false;
    state->inProximity = false;
    m_server->focus().notePointerHover(nullptr);
  }

  void Cursor::handleTabletToolTip(void* data) {
    if (InputCapture* capture = m_server->inputCapture(); capture != nullptr) {
      capture->suspend();
    }
    auto* event = static_cast<wlr_tablet_tool_tip_event*>(data);
    noteActivity();
    if (event->state == WLR_TABLET_TOOL_TIP_DOWN) {
      m_server->notifyInputActivity();
    } else {
      m_server->notifyIdleActivity();
    }
    if (event->state == WLR_TABLET_TOOL_TIP_DOWN) {
      m_server->bindings().cancelModifierTap();
    }
    TabletToolState* state = toolState(event->tool);
    const bool down = event->state == WLR_TABLET_TOOL_TIP_DOWN;
    if (state->emulating) {
      state->tipDown = down;
      processButton(
          state->tool, event->time_msec, BTN_LEFT,
          down ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED
      );
      wlr_seat_pointer_notify_frame(m_server->seat()->wlr());
      return;
    }
    if (down) {
      state->tipDown = true;
      // Click-to-focus parity with processButton.
      double sx = 0;
      double sy = 0;
      wlr_surface* surface = nullptr;
      LayerSurface* layer = nullptr;
      View* view = m_server->focus().viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);
      if (layer != nullptr) {
        if (!isXdgPopupSurface(surface)) {
          layer->focus();
        }
      } else if (
          m_server->focus().exclusiveKeyboardLayer() == nullptr && view != nullptr && !isXdgPopupSurface(surface)
      ) {
        m_server->focus().focusView(view, FocusReason::PointerPress);
      }
      wlr_tablet_v2_tablet_tool_notify_down(state->v2);
      wlr_tablet_tool_v2_start_implicit_grab(state->v2);
    } else {
      state->tipDown = false;
      wlr_tablet_v2_tablet_tool_notify_up(state->v2);
    }
  }

  void Cursor::handleTabletToolButton(void* data) {
    if (InputCapture* capture = m_server->inputCapture(); capture != nullptr) {
      capture->suspend();
    }
    auto* event = static_cast<wlr_tablet_tool_button_event*>(data);
    noteActivity();
    if (event->state == WLR_BUTTON_PRESSED) {
      m_server->notifyInputActivity();
    } else {
      m_server->notifyIdleActivity();
    }
    TabletToolState* state = toolState(event->tool);
    const bool pressed = event->state == WLR_BUTTON_PRESSED;
    if (!state->emulating) {
      wlr_tablet_v2_tablet_tool_notify_button(
          state->v2, event->button,
          pressed ? ZWP_TABLET_PAD_V2_BUTTON_STATE_PRESSED : ZWP_TABLET_PAD_V2_BUTTON_STATE_RELEASED
      );
      return;
    }
    uint32_t mapped = event->button;
    if (mapped == BTN_STYLUS) {
      mapped = BTN_RIGHT;
    } else if (mapped == BTN_STYLUS2) {
      mapped = BTN_MIDDLE;
    } else if (mapped == BTN_STYLUS3) {
      mapped = BTN_SIDE;
    }
    processButton(
        state->tool, event->time_msec, mapped,
        pressed ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED
    );
    wlr_seat_pointer_notify_frame(m_server->seat()->wlr());
  }

} // namespace umbriel
