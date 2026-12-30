#include "view/window_activation.h"

#include "core/seat_focus.h"
#include "core/state_events.h"
#include "focus/focus_manager.h"
#include "overview/overview.h"
#include "view/foreign_toplevel.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"

namespace umbriel {

  WindowActivation::WindowActivation(
      View& view, SeatFocus& seat, StateEvents& events, FocusManager& focus, const Overview& overview,
      const std::function<void(View&)>& warpPointer
  )
      : m_view(view), m_seat(seat), m_events(events), m_focus(focus), m_overview(overview), m_warpPointer(warpPointer) {
  }

  void WindowActivation::focus(bool withKeyboard, bool raise) {
    if ((!m_view.ownWorkspaceShown() && !m_view.placement().ownPinned()) || !m_view.role().acceptsKeyboardFocus()) {
      return;
    }

    wlr_seat* seat = m_seat.seat();
    wlr_surface* surface = m_view.role().surface();
    // Always clear other views first: the previous seat surface may be a layer, so
    // deactivating only that surface can leave another window's focus border on.
    m_focus.deactivateViews(&m_view);

    if (raise) {
      m_view.stacking().raise();
    }
    if (!m_view.role().scheduledActivated()) {
      m_view.role().setActivated(true);
    } else {
      m_view.role().reclaimFocus();
    }
    m_view.focusChrome().setFocused(true);
    set(true);

    if (!withKeyboard) {
      return;
    }

    // Re-focusing the popup's owning toplevel must preserve its active XDG
    // keyboard grab. Ending that grab tells wlroots to dismiss the popup.
    if (seat->keyboard_state.focused_surface == surface) {
      return;
    }

    // A popup can still own wlroots' keyboard grab when its dismissing click
    // reaches another view. Let that click transfer the seat immediately
    // instead of losing the enter to a popup that is about to disappear. A
    // data-device drag is different: it deliberately owns the grab until the
    // initiating button is released, and FocusManager replays the selected
    // view when that happens.
    if (seat->drag == nullptr && wlr_seat_keyboard_has_grab(seat)) {
      wlr_seat_keyboard_end_grab(seat);
    }
    m_seat.enter(surface);
  }

  void WindowActivation::activateForeign() {
    m_focus.focusView(&m_view, FocusReason::ForeignActivation);
    if (config().input.cursor.followsFocus && !m_overview.active()) {
      m_warpPointer(m_view);
    }
  }

  void WindowActivation::set(bool activated) {
    if (m_activated == activated) {
      return;
    }
    m_activated = activated;
    m_view.foreign().setActivated(activated);
    m_events.changed(StateEvent::Windows);
  }

  void WindowActivation::setUrgent(bool urgent) {
    if (m_urgent == urgent) {
      return;
    }
    m_urgent = urgent;
    if (m_view.ownWorkspace() != nullptr) {
      m_view.ownWorkspace()->updateUrgent();
      // A hidden tab can only ask for attention through its slot in the bar.
      m_view.ownWorkspace()->tabs().memberChanged(&m_view);
    }
    m_events.changed(StateEvent::Windows);
  }

  void WindowActivation::acknowledgeAttention() {
    m_view.role().withdrawAttention();
    setUrgent(false);
  }

} // namespace umbriel
