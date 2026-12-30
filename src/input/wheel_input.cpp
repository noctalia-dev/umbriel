#include "input/wheel_input.h"

#include "config/config.h"
#include "core/seat_focus.h"
#include "focus/focus_manager.h"
#include "focus/hit_test.h"
#include "input/bindings.h"
#include "input/cursor.h"
#include "input/hit_rules.h"
#include "input/input_activity.h"
#include "input/input_capture.h"
#include "layer/layer_surfaces.h"
#include "overview/overview.h"
#include "scene/screenshot_selection.h"
#include "scene/ssd_frame.h"
#include "view/pointer_hold.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <cmath>

namespace umbriel {

  namespace {
    // Application scroll multiplier for one axis event. Touchpads use `[input.touchpad] scroll_factor` times the
    // `touchpad_scroll_factor` rule of the window under the pointer; other libinput pointers use
    // `[input.mouse] scroll_factor`. Read per event so a reload applies on the next axis; unset values stay at 1.0.
    double appScrollFactor(wlr_pointer* pointer, bool vertical, View* view) {
      if (pointer == nullptr || !wlr_input_device_is_libinput(&pointer->base)) {
        return 1.0;
      }
      libinput_device* device = wlr_libinput_get_device_handle(&pointer->base);
      if (device == nullptr) {
        return 1.0;
      }
      const bool touchpad = libinput_device_config_tap_get_finger_count(device) != 0;
      const std::optional<InputConfig::Touchpad::ScrollFactor>& factor =
          touchpad ? config().input.touchpad.scrollFactor : config().input.mouse.scrollFactor;
      const double windowFactor = touchpad && view != nullptr ? view->rules().touchpadScrollFactor() : 1.0;
      return windowFactor * (factor ? (vertical ? factor->vertical : factor->horizontal).value_or(1.0) : 1.0);
    }

    WheelDirection directionOf(bool vertical, double travel) {
      if (vertical) {
        return travel < 0 ? WheelDirection::Up : WheelDirection::Down;
      }
      return travel < 0 ? WheelDirection::Left : WheelDirection::Right;
    }
  } // namespace

  void WheelInput::reset() {
    m_travel[0] = m_travel[1] = 0;
    m_titleBarView = nullptr;
  }

  void WheelInput::forgetView(const View* view) {
    if (m_titleBarView == view) {
      m_titleBarView = nullptr;
    }
  }

  void WheelInput::handle(const wlr_pointer_axis_event& event) {
    const bool vertical = event.orientation == WL_POINTER_AXIS_VERTICAL_SCROLL;
    if (m_path.selection.selecting()) {
      m_path.activity.noteStarted();
      if (vertical) {
        m_path.selection.axis(event.delta != 0 ? event.delta : event.delta_discrete / 8.0);
      }
      return;
    }
    if (m_path.capture.capturesPointer()) {
      m_path.activity.noteContinued();
      if (m_path.capture.observesPointer(&event.pointer->base)) {
        m_path.capture.captureAxis(event.orientation, event.delta, event.delta_discrete);
      }
      return;
    }
    m_cursor.noteActivity();
    if (event.delta == 0 && event.delta_discrete == 0) {
      m_path.activity.noteContinued();
    } else {
      m_path.activity.noteStarted();
    }
    m_path.bindings.cancelModifierTap();
    m_cursor.hotZones().cancelCorner();

    Overview& overview = m_targets.desktop.overview;
    if (event.source == WL_POINTER_AXIS_SOURCE_FINGER
        && overview.cardDrag().consumeTail(event.pointer, vertical, event.delta == 0)) {
      return;
    }

    const double travel = event.delta_discrete != 0 ? static_cast<double>(event.delta_discrete) : event.delta;
    const Step step{
        .event = event,
        .vertical = vertical,
        .direction = directionOf(vertical, travel),
        .notches = event.delta_discrete != 0 ? static_cast<double>(event.delta_discrete) / 120.0 : event.delta / 15.0,
        .modifiers = m_path.bindings.modifiers(),
    };
    if (scrollOverview(step)) {
      return;
    }

    // The axis is not going to the filmstrip: a modifier chord, a panel underneath, or no overview at all. Whatever
    // gesture was in flight has lost its input stream.
    overview.navigation().cancel();

    // Arm only when a bind matches this exact direction and modifier set.
    const uint32_t effective = step.modifiers & ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2);
    const bool armed = std::ranges::any_of(config().keybinds, [&](const Keybind& bind) {
      return bind.wheel == step.direction
          && effective == (bind.modifiers | (bind.useMod ? config().general.modMask() : 0));
    });
    if (vertical) {
      if (!armed && effective == 0 && scrollTitleBar(step)) {
        return;
      }
      // Horizontal events keep the partial notch: a touchpad interleaves both axes.
      m_titleBarView = nullptr;
    }
    // An unmodified wheel over a tab bar steps through its tabs.
    if (!armed && effective == 0 && scrollTabBar(step)) {
      return;
    }
    if (armed) {
      runBinds(step);
    } else {
      deliver(step);
    }
  }

  bool WheelInput::scrollOverview(const Step& step) {
    const uint32_t effective = step.modifiers & ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2);
    const bool finger = step.event.source == WL_POINTER_AXIS_SOURCE_FINGER;
    const bool shiftWheel = effective == WLR_MODIFIER_SHIFT && !finger;
    // Shift maps vertical wheel travel onto the horizontal axis. The switcher owns scrolling even with Alt held.
    Overview& overview = m_targets.desktop.overview;
    const bool unbound = overview.switching()
        || effective == 0
        || (shiftWheel && !m_path.bindings.bindsWheel(step.direction, step.modifiers));
    if (!overview.active() || !unbound) {
      return false;
    }
    const double x = m_cursor.wlr()->x;
    const double y = m_cursor.wlr()->y;
    if (!overview.switching() && overviewPassthroughLayer(m_targets.hitTest.viewAt(x, y).layer)) {
      return false;
    }
    if (!overview.interactive()) {
      return true;
    }
    if (finger) {
      reset();
      // libinput already applies natural scrolling to axis events.
      overview.handleTouchpadAxis(step.event.pointer, step.vertical, step.event.delta, step.event.time_msec, x, y);
      return true;
    }
    const bool vertical = step.vertical && !shiftWheel;
    double& travel = m_travel[vertical ? 0 : 1];
    travel +=
        step.notches * (vertical ? config().overview.scrollFactorVertical : config().overview.scrollFactorHorizontal);
    while (std::abs(travel) >= 1.0) {
      overview.handleAxisNotch(vertical, travel, x, y);
      travel -= std::copysign(1.0, travel);
    }
    return true;
  }

  bool WheelInput::scrollTabBar(const Step& step) {
    const double x = m_cursor.wlr()->x;
    const double y = m_cursor.wlr()->y;
    const std::optional<TabHit> hit = tabBarHitAt(m_targets, x, y, m_targets.hitTest.viewAt(x, y));
    Workspace* workspace = hit ? hit->tab->workspace() : nullptr;
    if (workspace == nullptr || !workspace->layoutConfig().tabs.scrollSwitchesTabs) {
      return false;
    }
    double& travel = step.accumulated(m_travel);
    travel += step.notches;
    while (std::abs(travel) >= 1.0) {
      const int direction = travel < 0 ? -1 : 1;
      travel -= direction;
      if (View* target = workspace->tabs().stepFrom(hit->tab, direction)) {
        m_targets.focus.focusView(target, FocusReason::PointerPress);
      }
    }
    return true;
  }

  View* WheelInput::titleBarTarget() const {
    wlr_seat* seat = m_session.seat.seat();
    if (!m_targets.hold.none()
        || m_targets.desktop.layers.exclusiveKeyboard() != nullptr
        || m_targets.desktop.overview.active()
        || m_cursor.focus().pinned()
        || seat->drag != nullptr
        || wlr_seat_pointer_has_grab(seat)) {
      return nullptr;
    }
    const auto hit = m_targets.hitTest.ssdFrameAt(m_cursor.wlr()->x, m_cursor.wlr()->y);
    return hit && hit->part == SsdFramePart::TitleBar && !hit->view->attachment().blocked() ? hit->view : nullptr;
  }

  bool WheelInput::scrollTitleBar(const Step& step) {
    const auto& actions = config().appearance.titleBar.actions;
    const auto& action = step.direction == WheelDirection::Up ? actions.scrollUp : actions.scrollDown;
    if (!action || step.notches == 0) {
      return false;
    }
    View* target = titleBarTarget();
    if (target == nullptr) {
      return false;
    }
    if (m_titleBarView != target || std::signbit(m_titleBarTravel) != std::signbit(step.notches)) {
      m_titleBarTravel = 0.0;
      m_titleBarView = target;
    }
    m_titleBarTravel += step.notches;
    const int notches = static_cast<int>(std::abs(m_titleBarTravel));
    m_titleBarTravel -= std::copysign(static_cast<double>(notches), m_titleBarTravel);
    // An action can reload the config, or close, move or cover the bar the next notch is for.
    const Keybind bind = *action;
    for (int i = 0; i < notches && titleBarTarget() == target; ++i) {
      m_cursor.frameControls().runTitleBarAction(target, bind);
    }
    return true;
  }

  void WheelInput::deliver(const Step& step) {
    step.accumulated(m_travel) = 0;
    wlr_seat* seat = m_session.seat.seat();
    wlr_surface* focused = seat->pointer_state.focused_surface;
    View* view = focused != nullptr ? View::fromSurface(wlr_surface_get_root_surface(focused)) : nullptr;
    const double scale = appScrollFactor(step.event.pointer, step.vertical, view);
    // Touchpads send no value120, so this only scales wheel notches; wlroots accumulates partial ones.
    wlr_seat_pointer_notify_axis(
        seat, step.event.time_msec, step.event.orientation, step.event.delta * scale,
        static_cast<int32_t>(std::lround(step.event.delta_discrete * scale)), step.event.source,
        step.event.relative_direction
    );
  }

  void WheelInput::runBinds(const Step& step) {
    double& travel = step.accumulated(m_travel);
    travel += step.notches;
    while (std::abs(travel) >= 1.0) {
      if (m_path.bindings.handleWheel(directionOf(step.vertical, travel), step.modifiers)) {
        // A wheel action can move the strip without pointer motion. Recompute
        // the active target so release drops where the pointer now points.
        m_cursor.grab().updateDropTarget();
      }
      travel -= std::copysign(1.0, travel);
    }
  }

} // namespace umbriel
