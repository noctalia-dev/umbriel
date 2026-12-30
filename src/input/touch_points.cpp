#include "input/touch_points.h"

#include "config/config.h"
#include "core/log.h"
#include "core/seat_focus.h"
#include "core/session_state.h"
#include "focus/focus_manager.h"
#include "focus/hit_test.h"
#include "input/bindings.h"
#include "input/cursor.h"
#include "input/hit_rules.h"
#include "input/input_activity.h"
#include "input/input_capture.h"
#include "layer/layer_surface.h"
#include "layer/layer_surfaces.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/screenshot_selection.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <linux/input-event-codes.h>
#include <span>
#include <string_view>

namespace umbriel {

  namespace {
    constexpr Logger kLog("cursor");

    // A touchscreen is a physical panel, so with no map_to_output it follows the output the device reports, or else
    // the only enabled built-in panel. Two built-in panels are ambiguous and leave the device on the full layout.
    DesktopOutput* defaultTouchOutput(std::span<DesktopOutput* const> outputs, const char* reported) {
      DesktopOutput* builtin = nullptr;
      bool ambiguous = false;
      for (DesktopOutput* output : outputs) {
        if (!output->wlr()->enabled) {
          continue;
        }
        const std::string_view name = output->wlr()->name;
        if (reported != nullptr && name == reported) {
          return output;
        }
        if (name.starts_with("eDP-") || name.starts_with("LVDS-") || name.starts_with("DSI-")) {
          ambiguous = builtin != nullptr;
          builtin = output;
        }
      }
      return ambiguous ? nullptr : builtin;
    }
  } // namespace

  TouchPoints::TouchPoints(Cursor& cursor, SessionContext session, InputTargets targets, InputPath path)
      : m_cursor(cursor), m_session(session), m_targets(targets), m_path(path) {
    auto& events = cursor.wlr()->events;
    m_down.notify = onDown;
    wl_signal_add(&events.touch_down, &m_down);
    m_up.notify = onUp;
    wl_signal_add(&events.touch_up, &m_up);
    m_motion.notify = onMotion;
    wl_signal_add(&events.touch_motion, &m_motion);
    m_cancel.notify = onCancel;
    wl_signal_add(&events.touch_cancel, &m_cancel);
    m_frame.notify = onFrame;
    wl_signal_add(&events.touch_frame, &m_frame);
  }

  TouchPoints::~TouchPoints() {
    for (wl_listener* listener : {&m_down, &m_up, &m_motion, &m_cancel, &m_frame}) {
      wl_list_remove(&listener->link);
    }
  }

  void TouchPoints::onDown(wl_listener* listener, void* data) {
    TouchPoints* self;
    self = wl_container_of(listener, self, m_down);
    self->handleDown(*static_cast<wlr_touch_down_event*>(data));
  }

  void TouchPoints::onUp(wl_listener* listener, void* data) {
    TouchPoints* self;
    self = wl_container_of(listener, self, m_up);
    self->handleUp(*static_cast<wlr_touch_up_event*>(data));
  }

  void TouchPoints::onMotion(wl_listener* listener, void* data) {
    TouchPoints* self;
    self = wl_container_of(listener, self, m_motion);
    self->handleMotion(*static_cast<wlr_touch_motion_event*>(data));
  }

  void TouchPoints::onCancel(wl_listener* listener, void* data) {
    TouchPoints* self;
    self = wl_container_of(listener, self, m_cancel);
    self->handleCancel(*static_cast<wlr_touch_cancel_event*>(data));
  }

  void TouchPoints::onFrame(wl_listener* listener, void* /*data*/) {
    TouchPoints* self;
    self = wl_container_of(listener, self, m_frame);
    wlr_seat_touch_notify_frame(self->m_session.seat.seat());
  }

  void TouchPoints::mapToOutput(wlr_touch* touch) const {
    const std::string& configured = config().input.touch.mapToOutput;
    // wlroots leaves output_name unset for libinput devices; fall back to libinput's WL_OUTPUT udev property.
    const char* reported = touch->output_name;
    if (reported == nullptr && wlr_input_device_is_libinput(&touch->base)) {
      reported = libinput_device_get_output_name(wlr_libinput_get_device_handle(&touch->base));
    }
    const DesktopOutput* target = !configured.empty() ? m_targets.outputs.named(configured)
                                                      : defaultTouchOutput(m_targets.outputs.all(), reported);
    wlr_cursor_map_input_to_output(m_cursor.wlr(), &touch->base, target != nullptr ? target->wlr() : nullptr);
  }

  void TouchPoints::movePointer(wlr_touch* touch, uint32_t timeMsec, double x, double y) {
    const double oldX = m_cursor.wlr()->x;
    const double oldY = m_cursor.wlr()->y;
    wlr_cursor_warp_absolute(m_cursor.wlr(), &touch->base, x, y);
    m_cursor.processMotion(timeMsec, {.oldX = oldX, .oldY = oldY});
    wlr_seat_pointer_notify_frame(m_session.seat.seat());
  }

  void TouchPoints::handleDown(const wlr_touch_down_event& event) {
    if (m_path.selection.selecting()) {
      return;
    }
    m_path.capture.suspend();
    m_path.activity.noteStarted();
    m_path.bindings.cancelModifierTap();
    mapToOutput(event.touch);
    if (config().input.cursor.hideOnTouch) {
      m_cursor.image().hide();
    }

    double lx = 0;
    double ly = 0;
    wlr_cursor_absolute_to_layout_coords(m_cursor.wlr(), &event.touch->base, event.x, event.y, &lx, &ly);
    const SurfaceHit hit = m_targets.hitTest.viewAt(lx, ly);

    // A tap in overview activates like a left click.
    if (Overview& overview = m_targets.desktop.overview; overview.active()
        && !m_session.state.hidden()
        && (overview.switching() || !overviewPassthroughLayer(hit.layer))) {
      if (overview.interactive()) {
        overview.handleButton(BTN_LEFT, true, lx, ly, event.time_msec);
        overview.handleButton(BTN_LEFT, false, lx, ly, event.time_msec);
      }
      return;
    }

    const bool mayFocus = !m_session.state.hidden() && m_targets.desktop.layers.exclusiveKeyboard() == nullptr;
    if (mayFocus) {
      // A tap on a tab bar selects that tab, as a left click does.
      if (const std::optional<TabHit> tab = tabBarHitAt(m_targets, lx, ly, hit)) {
        if (tab->part != TabBarPart::Tab) {
          Workspace* home = tab->tab->workspace();
          if (View* target = home != nullptr
                  ? home->tabs().cycleFrom(tab->tab, tab->part == TabBarPart::PreviousTab ? -1 : 1)
                  : nullptr) {
            m_targets.focus.focusView(target, FocusReason::PointerPress);
          }
        } else {
          m_targets.focus.focusView(tab->tab, FocusReason::PointerPress);
        }
        return;
      }
    }
    if (hit.surface == nullptr) {
      return;
    }

    // Clients that never bound wl_touch (kitty, many toolkits) would drop the touch on the floor: deliver it as a
    // left-button drag instead, as the stylus does for clients without tablet-v2. One emulated finger at a time.
    wlr_seat* seat = m_session.seat.seat();
    if (!m_emulated && !wlr_surface_accepts_touch(hit.surface, seat)) {
      m_emulated = event.touch_id;
      movePointer(event.touch, event.time_msec, event.x, event.y);
      // The press shows the cursor: a hidden cursor holds no pointer focus, and the drag needs it. Release hides it.
      m_cursor.buttons().handle(&m_emulated, event.time_msec, BTN_LEFT, WL_POINTER_BUTTON_STATE_PRESSED);
      wlr_seat_pointer_notify_frame(seat);
      return;
    }

    // Focus the touched view (click-to-focus equivalent).
    if (mayFocus && !isXdgPopupSurface(hit.surface)) {
      if (hit.layer != nullptr) {
        hit.layer->focus();
      } else if (hit.view != nullptr) {
        m_targets.focus.focusView(hit.view, FocusReason::PointerPress);
      }
    }
    wlr_seat_touch_notify_down(seat, hit.surface, event.time_msec, event.touch_id, hit.sx, hit.sy);
  }

  void TouchPoints::handleUp(const wlr_touch_up_event& event) {
    m_path.activity.noteContinued();
    if (emulates(event.touch_id)) {
      releaseEmulated(event.time_msec);
      return;
    }
    wlr_seat_touch_notify_up(m_session.seat.seat(), event.time_msec, event.touch_id);
  }

  void TouchPoints::releaseEmulated(uint32_t timeMsec) {
    m_emulated.reset();
    m_cursor.buttons().handle(&m_emulated, timeMsec, BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
    wlr_seat_pointer_notify_frame(m_session.seat.seat());
    if (config().input.cursor.hideOnTouch) {
      m_cursor.image().hide();
    }
  }

  void TouchPoints::handleMotion(const wlr_touch_motion_event& event) {
    m_path.activity.noteStarted();
    if (emulates(event.touch_id)) {
      movePointer(event.touch, event.time_msec, event.x, event.y);
      return;
    }

    wlr_seat* seat = m_session.seat.seat();
    wlr_touch_point* point = wlr_seat_touch_get_point(seat, event.touch_id);
    if (point == nullptr) {
      kLog.warn("touch motion id={} has no active seat point", event.touch_id);
      return;
    }
    if (point->surface == nullptr) {
      kLog.warn("touch motion id={} has no target surface", event.touch_id);
      return;
    }

    double lx = 0;
    double ly = 0;
    wlr_cursor_absolute_to_layout_coords(m_cursor.wlr(), &event.touch->base, event.x, event.y, &lx, &ly);
    const std::optional<SurfacePoint> local = m_cursor.surfacePointAt(point->surface, lx, ly);
    if (!local) {
      kLog.warn(
          "touch motion id={} could not map target surface {} at layout=({}, {})", event.touch_id,
          static_cast<void*>(point->surface), lx, ly
      );
      return;
    }
    wlr_seat_touch_notify_motion(seat, event.time_msec, event.touch_id, local->sx, local->sy);
  }

  void TouchPoints::handleCancel(const wlr_touch_cancel_event& event) {
    m_path.activity.noteContinued();
    if (emulates(event.touch_id)) {
      releaseEmulated(event.time_msec);
      return;
    }

    wlr_seat* seat = m_session.seat.seat();
    wlr_touch_point* point = wlr_seat_touch_get_point(seat, event.touch_id);
    if (point != nullptr && point->client != nullptr) {
      wlr_seat_touch_notify_cancel(seat, point->client);
    }
  }

} // namespace umbriel
