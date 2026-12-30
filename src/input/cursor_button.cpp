#include "config/config.h"
#include "input/cursor.h"
#include "input/cursor_internal.h"
#include "input/gestures.h"
#include "input/seat.h"
#include "input/toplevel_drag.h"
#include "layer/layer_surface.h"
#include "layout/layout.h"
#include "lock/session_lock.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/ssd_frame.h"
#include "server/overlays.h"
#include "server/server.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "xwayland/xwayland.h"

#include <algorithm>
#include <bit>
#include <linux/input-event-codes.h>
#include <span>

namespace umbriel {

  using cursor_detail::isXdgPopupSurface;
  using cursor_detail::kDoubleClickMsec;
  using cursor_detail::kDoubleClickSlop;
  using cursor_detail::overviewPassthroughLayer;
  using cursor_detail::tabBarHitAt;

  void Cursor::processButton(const void* source, uint32_t timeMsec, uint32_t button, wl_pointer_button_state state) {
    dispatchButton(source, timeMsec, button, state);
    if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
      m_server->bindings().executeRelease(source, button);
      m_server->screenshots().resumeSelection();
    }
  }

  void Cursor::dispatchButton(const void* source, uint32_t timeMsec, uint32_t button, wl_pointer_button_state state) {
    const bool pressed = state == WL_POINTER_BUTTON_STATE_PRESSED;
    if (!pressed && m_clientPointerPress && m_clientPointerPress->button == button) {
      m_clientPointerPress.reset();
    }
    noteActivity();
    if (m_server->screenshots().selecting()) {
      m_server->notifyInputActivity();
      if (pressed) {
        m_swallowedButtons.push_back(button);
      } else {
        std::erase(m_swallowedButtons, button);
      }
      m_server->screenshots().button(button, pressed);
      return;
    }
    if (pressed) {
      m_server->focus().notePointerHover(nullptr);
      m_server->notifyInputActivity();
      cancelHotCorner();
      m_server->bindings().cancelModifierTap();
      if (m_server->overlays().dismissForPress(m_cursor->x, m_cursor->y, button)) {
        m_swallowedButtons.push_back(button);
        return;
      }
    } else {
      m_server->notifyIdleActivity();
      if (std::erase(m_switcherPresses, std::pair{source, button}) != 0) {
        if (auto* overview = m_server->overview();
            overview != nullptr && overview->switching() && !m_server->lock().active()) {
          overview->handleButton(button, false, m_cursor->x, m_cursor->y, timeMsec);
        }
        return;
      }
    }

    // Read before a bind can change the submap that it matched in.
    const std::optional<WindowDrag> drag = pressed ? windowDragFor(button) : std::nullopt;
    // Config mouse binds win over the overview and the built-in Mod+drag / Mod+resize grabs. Presses consumed here
    // swallow their paired release so clients never see an unmatched release.
    if (pressed && isPassthrough() && pressMouseBind(source, button)) {
      return;
    }
    if (!pressed && button == BTN_LEFT && m_ssdButtonPress.view != nullptr) {
      releaseSsdButton();
    }
    if (!pressed && std::erase(m_swallowedButtons, button) > 0) {
      return;
    }
    if (buttonDuringDataDrag(timeMsec, button, state)) {
      return;
    }

    // An interactive pointer operation ends only when its initiating button is released.
    if (m_grabButton != 0 && button != m_grabButton) {
      if (pressed) {
        m_swallowedButtons.push_back(button);
        toggleDragTarget(button);
      }
      return;
    }

    if (!pressed) {
      if (auto* grab = std::get_if<ScrollDragGrab>(&m_grab)) {
        if (button == grab->button) {
          m_server->gestures()->endPointerScroll(m_server->lock().active(), timeMsec);
          resetMode();
          // The grab cleared client focus on press and consumed every motion. Restore pointer delivery at the final
          // position without letting this synthetic pass override the column selected by the gesture.
          processMotion(timeMsec, m_cursor->x, m_cursor->y, false);
        }
        return;
      }
    }

    if (buttonInOverview(source, timeMsec, button, state)) {
      return;
    }
    if (!pressed) {
      releaseButton(timeMsec, button);
      return;
    }

    // An implicit grab belongs to the surface that received the first press.
    // Route additional presses there until every button has been released.
    if (wlr_seat* seat = m_server->seat()->wlr(); seat->drag == nullptr
        && seat->pointer_state.button_count > 0
        && seat->pointer_state.focused_surface != nullptr) {
      m_server->seat()->notifyPointerModifiers();
      wlr_seat_pointer_notify_button(seat, timeMsec, button, state);
      return;
    }

    double sx = 0;
    double sy = 0;
    wlr_surface* surface = nullptr;
    LayerSurface* layer = nullptr;
    View* view = m_server->focus().viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);

    if (m_server->lock().active()) {
      m_server->seat()->notifyPointerModifiers();
      wlr_seat_pointer_notify_button(m_server->seat()->wlr(), timeMsec, button, state);
      if (surface != nullptr) {
        if (wlr_session_lock_surface_v1* lockSurface = wlr_session_lock_surface_v1_try_from_wlr_surface(surface)) {
          if (auto* node = static_cast<LockSurface*>(lockSurface->data)) {
            node->focus();
          }
        }
      }
      return;
    }

    if (pressSsdFrame(timeMsec, button, drag, &view)) {
      return;
    }
    if (pressTabBar(button, drag, surface, view, layer)) {
      return;
    }
    if (drag && view != nullptr && pressWindowDrag(timeMsec, button, *drag, view)) {
      return;
    }
    if (!drag && pressTiledEdge(timeMsec, button)) {
      return;
    }
    deliverPress(timeMsec, button, surface, sx, sy, view, layer);
  }

  bool Cursor::pressTiledEdge(uint32_t timeMsec, uint32_t button) {
    if (button != BTN_LEFT) {
      return false;
    }
    const auto hit = tiledEdgeAtPointer();
    if (!hit) {
      return false;
    }
    clearPointerFocus();
    m_server->focus().focusView(hit->view, FocusReason::Grab);
    if (hit->view->scheduledMaximized()) {
      // Only a drag ends the maximize, not a click or double-click.
      m_grab = PendingResizeGrab{
          .view = hit->view,
          .button = button,
          .startX = m_cursor->x,
          .startY = m_cursor->y,
          .edges = hit->edges,
          .workspace = hit->view->workspace(),
          .layout = &hit->view->workspace()->layout(),
          .edgeDrag = true,
      };
      m_grabButton = button;
      return true;
    }
    const double dx = m_cursor->x - m_lastTiledEdgeClick.x;
    const double dy = m_cursor->y - m_lastTiledEdgeClick.y;
    if (m_lastTiledEdgeClick.view == hit->view
        && timeMsec - m_lastTiledEdgeClick.timeMsec <= kDoubleClickMsec
        && dx * dx + dy * dy <= kDoubleClickSlop * kDoubleClickSlop) {
      m_lastTiledEdgeClick = {};
      if (Workspace* workspace = hit->view->workspace(); workspace != nullptr && hit->across != nullptr) {
        workspace->evenOutTiledEdge(*hit->view, hit->edges, *hit->across);
      } else if (workspace != nullptr && std::has_single_bit(hit->edges)) {
        workspace->stretchTiledEdge(*hit->view, hit->edges);
      }
      m_swallowedButtons.push_back(button);
      return true;
    }
    m_lastTiledEdgeClick = {timeMsec, m_cursor->x, m_cursor->y, hit->view};
    return beginResize(hit->view, hit->edges, button, true);
  }

  bool Cursor::pressMouseBind(const void* source, uint32_t button) {
    const uint32_t modifiers = m_server->bindings().modifiers();
    const Keybind* release = m_server->bindings().matchMouse(button, modifiers, true);
    const bool releaseBound = release != nullptr;
    const bool keepOnRelease = releaseBound && keepsCheatsheet(*release);
    // Arm before the press action can replace configuration or change the submap.
    if (releaseBound) {
      m_server->bindings().pendingReleases().armRelease(source, button, *release);
    }
    bool mouseBindExecuted = false;
    const std::optional<Keybind> bound = m_server->bindings().handleMouse(button, modifiers, &mouseBindExecuted);
    // A click that dismisses the cheatsheet must not also reach the surface behind it.
    const bool keepCheatsheet = keepOnRelease || (bound && keepsCheatsheet(*bound, mouseBindExecuted));
    if (!keepCheatsheet && m_server->overlays().hideCheatsheet() && !bound.has_value() && !releaseBound) {
      m_swallowedButtons.push_back(button);
      return true;
    }
    if (bound.has_value()) {
      if (mouseBindExecuted
          && (bound->action == KeybindAction::WindowMoveDrag || bound->action == KeybindAction::WindowResizeDrag)) {
        // The rest of dispatch starts the drag, the same way as the built-in Mod drags.
        return false;
      }
      if (mouseBindExecuted && bound->action == KeybindAction::LayoutScrollDrag && beginScrollDrag(button)) {
        return true;
      }
      m_swallowedButtons.push_back(button);
      return true;
    }
    if (releaseBound) {
      m_swallowedButtons.push_back(button);
      return true;
    }
    return false;
  }

  void Cursor::releaseSsdButton() {
    const SsdButtonPress press = m_ssdButtonPress;
    m_ssdButtonPress = {};
    if (press.view->ssdFrame() != nullptr) {
      press.view->ssdFrame()->setPressed(SsdFramePart::None);
    }
    const auto hit = m_server->focus().ssdFrameAt(m_cursor->x, m_cursor->y);
    if (hit
        && hit->view == press.view
        && hit->part == press.part
        && m_server->focus().exclusiveKeyboardLayer() == nullptr
        && !press.view->blocked()) {
      if (press.part == SsdFramePart::Close) {
        press.view->requestClose();
      } else if (press.part == SsdFramePart::Maximize && press.view->ssdFrame()->maximizeEnabled()) {
        const bool maximized =
            press.view->maximizedToEdges() || press.view->scheduledMaximized() || press.view->floatingMaximized();
        press.view->setMaximizedLikeClientRequest(!maximized);
      } else if (press.part == SsdFramePart::Minimize) {
        press.view->requestMinimize();
      }
    }
  }

  bool Cursor::buttonDuringDataDrag(uint32_t timeMsec, uint32_t button, wl_pointer_button_state state) {
    // A client data-device drag owns the seat grab. Its initiating release must reach wlroots even when the drag began
    // from a panel over the overview. Otherwise the drag icon and both input grabs remain active indefinitely.
    wlr_seat* seat = m_server->seat()->wlr();
    if (seat->drag == nullptr) {
      return false;
    }
    m_server->seat()->notifyPointerModifiers();
    if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
      m_server->seat()->toplevelDrags().dropWithoutTarget(button);
    }
    wlr_seat_pointer_notify_button(seat, timeMsec, button, state);
    if (seat->drag == nullptr) {
      // The drag grab suppressed normal pointer motion. Re-run hit testing at
      // the unchanged position so the client can restore its hover cursor.
      processMotion(timeMsec, m_cursor->x, m_cursor->y);
    }
    return true;
  }

  void Cursor::forgetSwitcherPresses(const void* source) {
    if (std::erase_if(m_switcherPresses, [source](const auto& press) { return press.first == source; }) != 0) {
      m_server->screenshots().resumeSelection();
    }
  }

  bool Cursor::buttonInOverview(const void* source, uint32_t timeMsec, uint32_t button, wl_pointer_button_state state) {
    // Overview owns the pointer while it is up: cards are its own hit-test surface and the desktop underneath is inert.
    // Top/overlay layer surfaces stay interactive except in the modal switcher.
    Overview* overview = m_server->overview();
    if (overview == nullptr || !overview->active() || m_server->lock().active()) {
      return false;
    }
    const bool pressed = state == WL_POINTER_BUTTON_STATE_PRESSED;
    wlr_seat* seat = m_server->seat()->wlr();
    // Return a client press to the seat even if Escape already ended the drag and cleared pointer focus
    // (drag/external_drag). Otherwise the seat still considers the button down.
    const auto& pointer = seat->pointer_state;
    if (!pressed
        && std::ranges::contains(
            std::span(pointer.buttons, pointer.button_count), button, &wlr_seat_pointer_button::button
        )) {
      return false;
    }
    double sx = 0;
    double sy = 0;
    wlr_surface* surface = nullptr;
    LayerSurface* layer = nullptr;
    m_server->focus().viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);
    if (!overview->hasPointerGrab() && overviewPassthroughLayer(layer)) {
      if (surface != nullptr) {
        setPointerFocus(surface, sx, sy, timeMsec);
      }
      m_server->seat()->notifyPointerModifiers();
      wlr_seat_pointer_notify_button(seat, timeMsec, button, state);
      // The popup's xdg-shell grab already owns focus. Refocusing its parent layer would end the keyboard grab, whose
      // wlroots cancel handler also ends the pointer grab before the menu receives the matching release.
      if (pressed && !isXdgPopupSurface(surface)) {
        layer->focus();
      }
      return true;
    }
    if (pressed && overview->switching()) {
      m_switcherPresses.emplace_back(source, button);
    }
    overview->handleButton(button, pressed, m_cursor->x, m_cursor->y, timeMsec);
    return true;
  }

  void Cursor::releaseButton(uint32_t timeMsec, uint32_t button) {
    if (auto* grab = std::get_if<MoveGrab>(&m_grab)) {
      if (grab->pending) {
        resetMode();
      } else {
        finishMove();
      }
      return;
    }
    if (auto* grab = std::get_if<TiledResizeGrab>(&m_grab)) {
      // A click that moved nothing leaves the layout as it was.
      if (grab->edgeDrag && (m_cursor->x != grab->startX || m_cursor->y != grab->startY)) {
        grab->session->closeStartGap();
      }
      if (grab->workspace != nullptr) {
        if (grab->workspace->focusedView() == grab->view) {
          grab->workspace->reevaluateFocusedColumn();
        }
        grab->workspace->markArrange(true);
      }
      resetMode();
      return;
    }
    if (std::holds_alternative<FloatingResizeGrab>(m_grab)) {
      resetMode();
      return;
    }
    if (const auto* pending = std::get_if<PendingResizeGrab>(&m_grab)) {
      revealClickedTile(pending->view);
      // A deferred resize that never left the click's slop ends as a plain
      // click. Its press reached no client, so swallow the release too rather
      // than deliver an unmatched one; a Mod+right-click pair stays recorded
      // for the double-click.
      resetMode();
      return;
    }
    m_server->seat()->notifyPointerModifiers();
    wlr_seat_pointer_notify_button(m_server->seat()->wlr(), timeMsec, button, WL_POINTER_BUTTON_STATE_RELEASED);

    // After the final release, realign pointer focus (pinned by the implicit grab) with the surface under the cursor,
    // retaining panel focus in overview so release-driven menus keep their pointer anchor.
    if (m_server->seat()->wlr()->pointer_state.button_count == 0) {
      refreshPointerFocus();
    }

    resetMode();
  }

  bool Cursor::pressSsdFrame(uint32_t timeMsec, uint32_t button, std::optional<WindowDrag> drag, View** view) {
    // Scene hit testing lets covered chrome stay covered by windows and panels. A window drag on the frame grabs the
    // window as it does on its content.
    if (m_server->focus().exclusiveKeyboardLayer() != nullptr
        || !isPassthrough()
        || wlr_seat_pointer_has_grab(m_server->seat()->wlr())) {
      return false;
    }
    const auto hit = m_server->focus().ssdFrameAt(m_cursor->x, m_cursor->y);
    if (!hit) {
      return false;
    }
    if (drag) {
      *view = hit->view;
      return false;
    }
    View* target = hit->view;
    clearPointerFocus();
    if (button == BTN_LEFT && hit->part == SsdFramePart::Resize) {
      m_server->focus().focusView(target, FocusReason::Grab);
      if (beginResize(target, hit->edges, button)) {
        return true;
      }
    } else if (button == BTN_LEFT && hit->part == SsdFramePart::TitleBar) {
      const auto& action = config().appearance.titleBar.actions.doubleClick;
      m_server->focus().focusView(target, FocusReason::PointerPress);
      const double dx = m_cursor->x - m_lastTitleBarClick.x;
      const double dy = m_cursor->y - m_lastTitleBarClick.y;
      if (action
          && !target->blocked()
          && m_lastTitleBarClick.view == target
          && timeMsec - m_lastTitleBarClick.timeMsec <= kDoubleClickMsec
          && dx * dx + dy * dy <= kDoubleClickSlop * kDoubleClickSlop) {
        m_lastTitleBarClick = {};
        runTitleBarAction(target, *action);
      } else {
        m_lastTitleBarClick = {timeMsec, m_cursor->x, m_cursor->y, target};
        if (beginMove(target, button, true)) {
          std::get<MoveGrab>(m_grab).titleBar = true;
          return true;
        }
      }
    } else if (
        (button == BTN_MIDDLE || button == BTN_RIGHT) && hit->part == SsdFramePart::TitleBar && !target->blocked()
    ) {
      const auto& actions = config().appearance.titleBar.actions;
      if (const auto& action = button == BTN_MIDDLE ? actions.middleClick : actions.rightClick) {
        m_lastTitleBarClick = {};
        runTitleBarAction(target, *action);
      }
    } else if (
        button == BTN_LEFT
        && !target->blocked()
        && (hit->part == SsdFramePart::Close
            || hit->part == SsdFramePart::Minimize
            || (hit->part == SsdFramePart::Maximize && target->ssdFrame()->maximizeEnabled()))
    ) {
      m_server->focus().focusView(target, FocusReason::PointerPress);
      m_ssdButtonPress = {target, hit->part};
      target->ssdFrame()->setPressed(hit->part);
    }
    m_swallowedButtons.push_back(button);
    return true;
  }

  void Cursor::runTitleBarAction(View* target, const Keybind& bind) {
    m_server->focus().focusView(target, FocusReason::PointerPress);
    // Follows client_maximize, like the maximize button on the same bar.
    if (bind.action == KeybindAction::ToggleMaximize) {
      const bool maximized = target->maximizedToEdges() || target->scheduledMaximized() || target->floatingMaximized();
      target->setMaximizedLikeClientRequest(!maximized);
      return;
    }
    // Actions run on the focused window, which is another one when the target refuses the keyboard.
    if (m_server->seat()->wlr()->keyboard_state.focused_surface == target->inputDelegate()->rootSurface()) {
      m_server->bindings().execute(bind);
    }
  }

  bool Cursor::pressTabBar(
      uint32_t button, std::optional<WindowDrag> drag, wlr_surface* surface, View* view, LayerSurface* layer
  ) {
    // A press on a tab bar is the compositor's: no client sees it or its release. The left button or a move drag
    // selects the tab and holds it, so dragging it past the threshold pulls it out of its column like any tiled window.
    const std::optional<TabHit> hit = tabBarHitAt(*m_server, m_cursor->x, m_cursor->y, surface, view, layer);
    if (!hit) {
      return false;
    }
    const bool holdsTab = drag ? *drag == WindowDrag::Move : button == BTN_LEFT;
    const bool keyboardFree = m_server->focus().exclusiveKeyboardLayer() == nullptr;
    Workspace* home = hit->tab->workspace();
    if (hit->part != TabBarPart::Tab) {
      // A cycle button selects the tab before or after the one on show, wrapping at the ends.
      if (button == BTN_LEFT && keyboardFree && home != nullptr) {
        if (View* target = home->tabs().cycleFrom(hit->tab, hit->part == TabBarPart::PreviousTab ? -1 : 1)) {
          m_server->focus().focusView(target, FocusReason::PointerPress);
        }
      }
    } else if (holdsTab && keyboardFree) {
      m_server->focus().focusView(hit->tab, FocusReason::PointerPress);
      if (beginMove(hit->tab, button)) {
        return true;
      }
    } else if (
        button == BTN_MIDDLE && !drag && keyboardFree && home != nullptr && home->layoutConfig().tabs.middleClickCloses
    ) {
      hit->tab->requestClose();
    }
    m_swallowedButtons.push_back(button);
    return true;
  }

  bool Cursor::pressWindowDrag(uint32_t timeMsec, uint32_t button, WindowDrag drag, View* view) {
    if (drag == WindowDrag::Move) {
      m_server->focus().focusView(view, FocusReason::Grab);
      if (!beginMove(view, button)) {
        return false;
      }
      std::get<MoveGrab>(m_grab).carryTabGroup = true;
      return true;
    }
    if (view->attachedUtility()) {
      view = view->placementRoot();
    }
    m_server->focus().focusView(view, FocusReason::Grab);
    if (config().input.modRightDoubleClick == ModRightDoubleClick::None) {
      beginResize(view, view->tiled() ? 0 : floatResizeEdges(view), button);
      return true;
    }
    // A second Mod+right-click on the same window within the double-click
    // window applies the opposite maximize state with a titlebar
    // double-click's semantics. The direction is read at this press: the
    // first press only holds a deferred grab (below), so no grab has
    // perturbed the maximize state in between.
    if (isModRightDoubleClick(timeMsec, view)) {
      // Completing a pair clears the record so a third rapid click starts a
      // fresh window. No grab owns this press, so its release would reach the
      // client unmatched; swallow both like the tab-bar path does.
      m_lastModRightClick = ModRightClick{};
      m_swallowedButtons.push_back(button);
      const bool wasMaximized = view->maximizedToEdges() || view->scheduledMaximized() || view->floatingMaximized();
      view->setMaximizedLikeClientRequest(!wasMaximized);
      return true;
    }
    recordModRightClick(timeMsec, view);
    // Defer the grab until the pointer leaves the slop: a grab would drop the
    // maximize state the second click reads. Edges are snapshotted at the
    // press point; a press proposing none is a plain click.
    const uint32_t edges = view->tiled() ? tiledResizeEdges(view, m_cursor->x, m_cursor->y) : floatResizeEdges(view);
    if (edges != 0) {
      m_grab = PendingResizeGrab{
          .view = view,
          .button = button,
          .startX = m_cursor->x,
          .startY = m_cursor->y,
          .edges = edges,
          .workspace = view->tiled() ? view->workspace() : nullptr,
          .layout = view->tiled() && view->workspace() != nullptr ? &view->workspace()->layout() : nullptr,
      };
      m_grabButton = button;
      updateInteractiveCursor(view);
    } else if (view->tiled()) {
      revealClickedTile(view);
    }
    return true;
  }

  void Cursor::deliverPress(
      uint32_t timeMsec, uint32_t button, wlr_surface* surface, double sx, double sy, View* view, LayerSurface* layer
  ) {
    // Pointer focus must match the surface under the cursor before the button
    // event so wl_data_device drag serial validation succeeds. A button carries no coordinates, so this also sends the
    // motion a client needs when the scene moved under a still cursor.
    wlr_seat* seat = m_server->seat()->wlr();
    if (surface != nullptr) {
      setPointerFocus(surface, sx, sy, timeMsec);
    } else {
      clearPointerFocus();
    }

    m_server->seat()->notifyPointerModifiers();
    const uint32_t serial = wlr_seat_pointer_notify_button(seat, timeMsec, button, WL_POINTER_BUTTON_STATE_PRESSED);
    if (serial != 0 && seat->pointer_state.button_count == 1) {
      m_clientPointerPress = ClientPointerPress{.button = button, .serial = serial, .x = m_cursor->x, .y = m_cursor->y};
    }
    if (layer != nullptr) {
      if (!isXdgPopupSurface(surface)) {
        layer->focus();
      }
    } else if (m_server->focus().exclusiveKeyboardLayer() == nullptr) {
      if (view != nullptr) {
        if (!isXdgPopupSurface(surface)) {
          m_server->focus().focusView(view, FocusReason::PointerPress);
        }
      } else if (surface == nullptr || wlr_xwayland_surface_try_from_wlr_surface(surface) == nullptr) {
        // A press on an override-redirect X11 menu leaves the keyboard with the menu.
        wlr_output* wlrOutput = wlr_output_layout_output_at(m_server->outputs().layout(), m_cursor->x, m_cursor->y);
        Output* output = m_server->outputs().fromWlr(wlrOutput);
        // A press on a modal scratchpad's backdrop dismisses it.
        if (ScratchpadManager* pad = m_server->scratchpadManager(); pad != nullptr && pad->modalOn(output)) {
          pad->dismissOn(output);
        }
        m_server->focus().refocusExplicit(output);
      }
    }
  }

} // namespace umbriel
