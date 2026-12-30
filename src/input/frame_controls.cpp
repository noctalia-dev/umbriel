#include "input/frame_controls.h"

#include "config/config.h"
#include "core/seat_focus.h"
#include "focus/focus_manager.h"
#include "focus/hit_test.h"
#include "input/bindings.h"
#include "input/cursor.h"
#include "layer/layer_surfaces.h"
#include "scene/ssd_frame.h"
#include "view/pointer_hold.h"
#include "view/view.h"
#include "wlr.h"

#include <linux/input-event-codes.h>
#include <utility>

namespace umbriel {

  namespace {
    void toggleMaximized(View& view) {
      const bool maximized =
          view.maximize().toEdges() || view.role().scheduledMaximized() || view.maximize().floatingMaximized();
      view.maximize().setLikeClientRequest(!maximized);
    }
  } // namespace

  bool FrameControls::actsOnClick(const View& view, SsdFramePart part) {
    return !view.attachment().blocked()
        && (part == SsdFramePart::Close
            || part == SsdFramePart::Minimize
            || (part == SsdFramePart::Maximize && view.chrome().ssdFrame()->maximizeEnabled()));
  }

  void FrameControls::forgetView(const View* view) {
    if (m_pressed.view == view) {
      m_pressed = {};
    }
    if (m_hovered == view) {
      m_hovered = nullptr;
    }
  }

  void FrameControls::hover(const std::optional<SsdFrameHit>& hit) {
    View* view = hit ? hit->view : nullptr;
    if (m_hovered != view && m_hovered != nullptr && m_hovered->chrome().ssdFrame() != nullptr) {
      m_hovered->chrome().ssdFrame()->setHovered(SsdFramePart::None);
    }
    m_hovered = view;
    if (view != nullptr) {
      view->chrome().ssdFrame()->setHovered(hit->part);
    }
    if (m_pressed.view != nullptr && m_pressed.view->chrome().ssdFrame() != nullptr) {
      m_pressed.view->chrome().ssdFrame()->setPressed(
          hit && view == m_pressed.view && hit->part == m_pressed.part ? m_pressed.part : SsdFramePart::None
      );
    }
  }

  void FrameControls::releaseButton() {
    const ButtonPress press = std::exchange(m_pressed, {});
    if (press.view->chrome().ssdFrame() != nullptr) {
      press.view->chrome().ssdFrame()->setPressed(SsdFramePart::None);
    }
    const auto hit = m_targets.hitTest.ssdFrameAt(m_cursor.wlr()->x, m_cursor.wlr()->y);
    if (!hit
        || hit->view != press.view
        || hit->part != press.part
        || m_targets.desktop.layers.exclusiveKeyboard() != nullptr
        || !actsOnClick(*press.view, press.part)) {
      return;
    }
    if (press.part == SsdFramePart::Close) {
      press.view->role().close();
    } else if (press.part == SsdFramePart::Maximize) {
      toggleMaximized(*press.view);
    } else if (press.part == SsdFramePart::Minimize) {
      press.view->minimize().request();
    }
  }

  std::optional<SsdFrameHit> FrameControls::reachable() const {
    if (m_targets.desktop.layers.exclusiveKeyboard() != nullptr
        || !m_targets.hold.none()
        || wlr_seat_pointer_has_grab(m_session.seat.seat())) {
      return std::nullopt;
    }
    // Scene hit testing lets covered chrome stay covered by windows and panels.
    return m_targets.hitTest.ssdFrameAt(m_cursor.wlr()->x, m_cursor.wlr()->y);
  }

  View* FrameControls::pointedWindow() const {
    const auto hit = reachable();
    return hit ? hit->view : nullptr;
  }

  FrameControls::Press FrameControls::press(uint32_t timeMsec, uint32_t button) {
    const auto hit = reachable();
    if (!hit) {
      return Press::Missed;
    }
    View* target = hit->view;
    PointerGrab& grab = m_cursor.grab();
    m_cursor.focus().clear();
    if (button == BTN_LEFT && hit->part == SsdFramePart::Resize) {
      m_targets.focus.focusView(target, FocusReason::Grab);
      if (grab.beginResize(target, hit->edges, button)) {
        return Press::Grabbed;
      }
    } else if (button == BTN_LEFT && hit->part == SsdFramePart::TitleBar) {
      const auto& action = config().appearance.titleBar.actions.doubleClick;
      m_targets.focus.focusView(target, FocusReason::PointerPress);
      if (grab.titleBarClick(timeMsec, target, action && !target->attachment().blocked())) {
        runTitleBarAction(target, *action);
      } else if (grab.beginMove(target, button, {.deferUntilThreshold = true, .titleBar = true})) {
        return Press::Grabbed;
      }
    } else if (
        (button == BTN_MIDDLE || button == BTN_RIGHT)
        && hit->part == SsdFramePart::TitleBar
        && !target->attachment().blocked()
    ) {
      const auto& actions = config().appearance.titleBar.actions;
      if (const auto& action = button == BTN_MIDDLE ? actions.middleClick : actions.rightClick) {
        grab.forgetTitleBarClick();
        runTitleBarAction(target, *action);
      }
    } else if (button == BTN_LEFT && actsOnClick(*target, hit->part)) {
      m_targets.focus.focusView(target, FocusReason::PointerPress);
      m_pressed = {target, hit->part};
      target->chrome().ssdFrame()->setPressed(hit->part);
    }
    return Press::Swallowed;
  }

  void FrameControls::runTitleBarAction(View* target, const Keybind& bind) {
    m_targets.focus.focusView(target, FocusReason::PointerPress);
    // Follows client_maximize, like the maximize button on the same bar.
    if (bind.action == KeybindAction::ToggleMaximize) {
      toggleMaximized(*target);
      return;
    }
    // Actions run on the focused window, which is another one when the target refuses the keyboard.
    if (m_session.seat.surface() == target->attachment().inputDelegate()->role().surface()) {
      m_bindings.execute(bind);
    }
  }

} // namespace umbriel
