#include "input/pointer_buttons.h"

#include "config/config.h"
#include "core/seat_focus.h"
#include "core/session_state.h"
#include "focus/focus_manager.h"
#include "focus/hit_test.h"
#include "input/bindings.h"
#include "input/cursor.h"
#include "input/hit_rules.h"
#include "input/input_activity.h"
#include "input/seat.h"
#include "input/tiled_edges.h"
#include "input/toplevel_drag.h"
#include "layer/layer_surface.h"
#include "layer/layer_surfaces.h"
#include "lock/session_lock.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/screenshot_selection.h"
#include "view/pointer_hold.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/window_resize.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <bit>
#include <linux/input-event-codes.h>
#include <span>

namespace umbriel {

  PointerButtons::PointerButtons(
      Cursor& cursor, SessionContext session, InputTargets targets, InputPath path, Hooks hooks
  )
      : m_cursor(cursor), m_session(session), m_targets(targets), m_path(path), m_hooks(std::move(hooks)) {}

  void PointerButtons::forgetRelease(const void* source, uint32_t button) {
    m_path.bindings.pendingReleases().forgetPress(source, button);
    std::erase(m_swallowed, button);
  }

  void PointerButtons::forgetSource(const void* source) {
    if (std::erase_if(m_switcherPresses, [source](const auto& press) { return press.first == source; }) != 0) {
      m_path.selection.resume();
    }
  }

  void PointerButtons::forgetView(const View* view) {
    if (m_lastTiledEdgeClick.view == view) {
      m_lastTiledEdgeClick = {};
    }
  }

  void PointerButtons::handle(const void* source, uint32_t timeMsec, uint32_t button, wl_pointer_button_state state) {
    dispatch(source, timeMsec, button, state);
    if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
      m_path.bindings.executeRelease(source, button);
      m_path.selection.resume();
    }
  }

  void PointerButtons::dispatch(const void* source, uint32_t timeMsec, uint32_t button, wl_pointer_button_state state) {
    const bool pressed = state == WL_POINTER_BUTTON_STATE_PRESSED;
    const double x = m_cursor.wlr()->x;
    const double y = m_cursor.wlr()->y;
    PointerGrab& grab = m_cursor.grab();
    Overview& overview = m_targets.desktop.overview;
    if (!pressed) {
      grab.noteRelease(button);
    }
    m_cursor.noteActivity();
    if (m_path.selection.selecting()) {
      m_path.activity.noteStarted();
      if (pressed) {
        swallow(button);
      } else {
        std::erase(m_swallowed, button);
      }
      m_path.selection.button(button, pressed);
      return;
    }
    if (pressed) {
      m_targets.focus.notePointerHover(nullptr);
      m_path.activity.noteStarted();
      m_cursor.hotZones().cancelCorner();
      m_path.bindings.cancelModifierTap();
      const uint32_t modifiers = m_path.bindings.modifiers();
      const bool screenshotBind = m_targets.hold.none()
          && (isScreenshotBind(m_path.bindings.matchMouse(button, modifiers))
              || isScreenshotBind(m_path.bindings.matchMouse(button, modifiers, true)));
      if (m_hooks.dismissOverlays(x, y, screenshotBind)) {
        swallow(button);
        return;
      }
    } else {
      m_path.activity.noteContinued();
      if (std::erase(m_switcherPresses, std::pair{source, button}) != 0) {
        if (overview.switching() && !m_session.state.hidden()) {
          overview.handleButton(button, false, x, y, timeMsec);
        }
        return;
      }
    }

    // Read before a bind can change the submap that it matched in.
    const std::optional<WindowDrag> drag = pressed ? windowDragFor(m_path.bindings, button) : std::nullopt;
    // Config mouse binds win over the overview and the built-in Mod+drag / Mod+resize grabs. Presses consumed here
    // swallow their paired release so clients never see an unmatched release.
    if (pressed && grab.isPassthrough() && pressMouseBind(source, button)) {
      return;
    }
    if (!pressed && button == BTN_LEFT && m_cursor.frameControls().holdsButton()) {
      m_cursor.frameControls().releaseButton();
    }
    if (!pressed && std::erase(m_swallowed, button) > 0) {
      return;
    }
    if (duringDataDrag(timeMsec, button, state)) {
      return;
    }

    // An interactive pointer operation ends only when its initiating button is released.
    if (grab.button() != 0 && button != grab.button()) {
      if (pressed) {
        swallow(button);
        grab.toggleDragTarget(button);
      }
      return;
    }

    if (!pressed && grab.releaseScroll(timeMsec, button)) {
      return;
    }

    if (inOverview(source, timeMsec, button, state)) {
      return;
    }
    if (!pressed) {
      release(timeMsec, button);
      return;
    }

    // An implicit grab belongs to the surface that received the first press.
    // Route additional presses there until every button has been released.
    if (m_cursor.focus().pinned()) {
      m_path.seat.sendButton(timeMsec, button, state);
      return;
    }

    SurfaceHit target = m_targets.hitTest.viewAt(m_cursor.wlr()->x, m_cursor.wlr()->y);

    if (m_session.state.hidden()) {
      m_path.seat.sendButton(timeMsec, button, state);
      if (target.surface != nullptr) {
        if (wlr_session_lock_surface_v1* lockSurface =
                wlr_session_lock_surface_v1_try_from_wlr_surface(target.surface)) {
          if (auto* node = static_cast<LockSurface*>(lockSurface->data)) {
            node->focus();
          }
        }
      }
      return;
    }

    if (drag) {
      // A window drag on the frame grabs the window as it does on its content.
      if (View* framed = m_cursor.frameControls().pointedWindow()) {
        target.view = framed;
      }
    } else {
      switch (m_cursor.frameControls().press(timeMsec, button)) {
      case FrameControls::Press::Missed:
        break;
      case FrameControls::Press::Grabbed:
        return;
      case FrameControls::Press::Swallowed:
        swallow(button);
        return;
      }
    }
    if (pressTabBar(button, drag, target)) {
      return;
    }
    if (drag && target.view != nullptr && pressWindowDrag(timeMsec, button, *drag, target.view)) {
      return;
    }
    if (!drag && pressTiledEdge(timeMsec, button)) {
      return;
    }
    deliverPress(timeMsec, button, target);
  }

  bool PointerButtons::pressTiledEdge(uint32_t timeMsec, uint32_t button) {
    if (button != BTN_LEFT) {
      return false;
    }
    const auto hit = m_cursor.tiledEdge();
    if (!hit) {
      return false;
    }
    m_cursor.focus().clear();
    m_targets.focus.focusView(hit->view, FocusReason::Grab);
    if (hit->view->role().scheduledMaximized()) {
      // Only a drag ends the maximize, not a click or double-click.
      m_cursor.grab().beginPendingResize(hit->view, hit->edges, button, true);
      return true;
    }
    if (m_lastTiledEdgeClick.pairs(timeMsec, m_cursor.wlr()->x, m_cursor.wlr()->y, hit->view)) {
      m_lastTiledEdgeClick = {};
      if (Workspace* workspace = hit->view->workspace(); workspace != nullptr && hit->across != nullptr) {
        evenOutTiledEdge(*workspace, *hit->view, hit->edges, *hit->across);
      } else if (workspace != nullptr && std::has_single_bit(hit->edges)) {
        stretchTiledEdge(*workspace, *hit->view, hit->edges);
      }
      swallow(button);
      return true;
    }
    m_lastTiledEdgeClick = {timeMsec, m_cursor.wlr()->x, m_cursor.wlr()->y, hit->view};
    return m_cursor.grab().beginResize(hit->view, hit->edges, button, true);
  }

  bool PointerButtons::pressMouseBind(const void* source, uint32_t button) {
    Bindings& bindings = m_path.bindings;
    const uint32_t modifiers = bindings.modifiers();
    const Keybind* release = bindings.matchMouse(button, modifiers, true);
    const bool releaseBound = release != nullptr;
    const bool keepOnRelease = releaseBound && keepsCheatsheet(*release);
    // Arm before the press action can replace configuration or change the submap.
    if (releaseBound) {
      bindings.pendingReleases().armRelease(source, button, *release);
    }
    const std::optional<Bindings::BoundPress> bound = bindings.handleMouse(button, modifiers);
    const bool executed = bound && bound->outcome == BindOutcome::Consumed;
    // A click that dismisses the cheatsheet must not also reach the surface behind it.
    const bool keepCheatsheet = keepOnRelease || (bound && keepsCheatsheet(bound->bind, executed));
    if (!keepCheatsheet && m_hooks.hideCheatsheet() && !bound && !releaseBound) {
      swallow(button);
      return true;
    }
    if (executed) {
      const KeybindAction action = bound->bind.action;
      if (action == KeybindAction::WindowMoveDrag || action == KeybindAction::WindowResizeDrag) {
        // The rest of dispatch starts the drag, the same way as the built-in Mod drags.
        return false;
      }
      if (action == KeybindAction::LayoutScrollDrag && m_cursor.grab().beginScroll(button)) {
        return true;
      }
    }
    if (bound || releaseBound) {
      swallow(button);
      return true;
    }
    return false;
  }

  bool PointerButtons::duringDataDrag(uint32_t timeMsec, uint32_t button, wl_pointer_button_state state) {
    // A client data-device drag owns the seat grab. Its initiating release must reach wlroots even when the drag began
    // from a panel over the overview. Otherwise the drag icon and both input grabs remain active indefinitely.
    wlr_seat* seat = m_session.seat.seat();
    if (seat->drag == nullptr) {
      return false;
    }
    m_path.seat.notifyPointerModifiers();
    if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
      m_path.seat.toplevelDrags().dropWithoutTarget(button);
    }
    wlr_seat_pointer_notify_button(seat, timeMsec, button, state);
    if (seat->drag == nullptr) {
      // The drag grab suppressed normal pointer motion. Re-run hit testing at
      // the unchanged position so the client can restore its hover cursor.
      m_cursor.processMotion(timeMsec, {.oldX = m_cursor.wlr()->x, .oldY = m_cursor.wlr()->y});
    }
    return true;
  }

  bool
  PointerButtons::inOverview(const void* source, uint32_t timeMsec, uint32_t button, wl_pointer_button_state state) {
    // Overview owns the pointer while it is up: cards are its own hit-test surface and the desktop underneath is inert.
    // Top/overlay layer surfaces stay interactive except in the modal switcher.
    Overview& overview = m_targets.desktop.overview;
    if (!overview.active() || m_session.state.hidden()) {
      return false;
    }
    const bool pressed = state == WL_POINTER_BUTTON_STATE_PRESSED;
    // Return a client press to the seat even if Escape already ended the drag and cleared pointer focus
    // (drag/external_drag). Otherwise the seat still considers the button down.
    const auto& pointer = m_session.seat.seat()->pointer_state;
    if (!pressed
        && std::ranges::contains(
            std::span(pointer.buttons, pointer.button_count), button, &wlr_seat_pointer_button::button
        )) {
      return false;
    }
    const double x = m_cursor.wlr()->x;
    const double y = m_cursor.wlr()->y;
    const SurfaceHit hit = m_targets.hitTest.viewAt(x, y);
    if (!overview.hasPointerGrab() && overviewPassthroughLayer(hit.layer)) {
      if (hit.surface != nullptr) {
        m_cursor.focus().set(hit, timeMsec);
      }
      m_path.seat.sendButton(timeMsec, button, state);
      // The popup's xdg-shell grab already owns focus. Refocusing its parent layer would end the keyboard grab, whose
      // wlroots cancel handler also ends the pointer grab before the menu receives the matching release.
      if (pressed && !isXdgPopupSurface(hit.surface)) {
        hit.layer->focus();
      }
      return true;
    }
    if (pressed && overview.switching()) {
      m_switcherPresses.emplace_back(source, button);
    }
    overview.handleButton(button, pressed, x, y, timeMsec);
    return true;
  }

  void PointerButtons::release(uint32_t timeMsec, uint32_t button) {
    if (m_cursor.grab().release()) {
      return;
    }
    m_path.seat.sendButton(timeMsec, button, WL_POINTER_BUTTON_STATE_RELEASED);

    // After the final release, realign pointer focus (pinned by the implicit grab) with the surface under the cursor,
    // retaining panel focus in overview so release-driven menus keep their pointer anchor.
    if (m_session.seat.seat()->pointer_state.button_count == 0) {
      m_cursor.focus().refresh();
    }

    m_cursor.grab().reset();
  }

  bool PointerButtons::pressTabBar(uint32_t button, std::optional<WindowDrag> drag, const SurfaceHit& target) {
    // A press on a tab bar is the compositor's: no client sees it or its release. The left button or a move drag
    // selects the tab and holds it, so dragging it past the threshold pulls it out of its column like any tiled window.
    const std::optional<TabHit> hit = tabBarHitAt(m_targets, m_cursor.wlr()->x, m_cursor.wlr()->y, target);
    if (!hit) {
      return false;
    }
    const bool holdsTab = drag ? *drag == WindowDrag::Move : button == BTN_LEFT;
    const bool keyboardFree = m_targets.desktop.layers.exclusiveKeyboard() == nullptr;
    Workspace* home = hit->tab->workspace();
    if (hit->part != TabBarPart::Tab) {
      // A cycle button selects the tab before or after the one on show, wrapping at the ends.
      if (button == BTN_LEFT && keyboardFree && home != nullptr) {
        if (View* next = home->tabs().cycleFrom(hit->tab, hit->part == TabBarPart::PreviousTab ? -1 : 1)) {
          m_targets.focus.focusView(next, FocusReason::PointerPress);
        }
      }
    } else if (holdsTab && keyboardFree) {
      m_targets.focus.focusView(hit->tab, FocusReason::PointerPress);
      if (m_cursor.grab().beginMove(hit->tab, button, {})) {
        return true;
      }
    } else if (
        button == BTN_MIDDLE && !drag && keyboardFree && home != nullptr && home->layoutConfig().tabs.middleClickCloses
    ) {
      hit->tab->role().close();
    }
    swallow(button);
    return true;
  }

  bool PointerButtons::pressWindowDrag(uint32_t timeMsec, uint32_t button, WindowDrag drag, View* view) {
    PointerGrab& grab = m_cursor.grab();
    if (drag == WindowDrag::Move) {
      m_targets.focus.focusView(view, FocusReason::Grab);
      return grab.beginMove(view, button, {.carryTabGroup = true});
    }
    if (view->attachment().utility()) {
      view = view->attachment().root();
    }
    m_targets.focus.focusView(view, FocusReason::Grab);
    const double x = m_cursor.wlr()->x;
    const double y = m_cursor.wlr()->y;
    const bool doubleClick = config().input.modRightDoubleClick != ModRightDoubleClick::None;
    // A second Mod+right-click on the same window within the double-click
    // window applies the opposite maximize state with a titlebar
    // double-click's semantics. The direction is read at this press: the
    // first press only holds a deferred grab (below), so no grab has
    // perturbed the maximize state in between.
    if (doubleClick && grab.modRightClick(timeMsec, view)) {
      // No grab owns this press, so its release would reach the
      // client unmatched; swallow both like the tab-bar path does.
      swallow(button);
      const bool wasMaximized =
          view->maximize().toEdges() || view->role().scheduledMaximized() || view->maximize().floatingMaximized();
      view->maximize().setLikeClientRequest(!wasMaximized);
      return true;
    }
    const uint32_t edges = resizeEdgesAt(view, x, y);
    if (edges == 0 && !resizesFromCenter(view)) {
      // A press proposing no resize is a plain click.
      revealClickedTile(view);
      return true;
    }
    if (edges != 0 && !doubleClick) {
      grab.beginResize(view, view->placement().tiled() ? 0 : edges, button);
      return true;
    }
    // Defer the grab until the pointer leaves the slop: a grab would drop the
    // maximize state the second click reads. Edges are snapshotted at the
    // press point. A center press always waits for motion, so a click keeps a region placement.
    grab.beginPendingResize(view, edges, button);
    m_cursor.refreshInteractiveCursor();
    return true;
  }

  void PointerButtons::deliverPress(uint32_t timeMsec, uint32_t button, const SurfaceHit& target) {
    // Pointer focus must match the surface under the cursor before the button
    // event so wl_data_device drag serial validation succeeds. A button carries no coordinates, so this also sends the
    // motion a client needs when the scene moved under a still cursor.
    m_cursor.focus().set(target, timeMsec);

    const uint32_t serial = m_path.seat.sendButton(timeMsec, button, WL_POINTER_BUTTON_STATE_PRESSED);
    if (serial != 0 && m_session.seat.seat()->pointer_state.button_count == 1) {
      m_cursor.grab().notePress(button, serial);
    }
    if (target.layer != nullptr) {
      if (!isXdgPopupSurface(target.surface)) {
        target.layer->focus();
      }
      return;
    }
    if (m_targets.desktop.layers.exclusiveKeyboard() != nullptr) {
      return;
    }
    if (target.view != nullptr) {
      if (!isXdgPopupSurface(target.surface)) {
        m_targets.focus.focusView(target.view, FocusReason::PointerPress);
      }
      return;
    }
#if UMBRIEL_HAS_XWAYLAND
    // A press on an override-redirect X11 menu leaves the keyboard with the menu.
    if (target.surface != nullptr && wlr_xwayland_surface_try_from_wlr_surface(target.surface) != nullptr) {
      return;
    }
#endif
    DesktopOutput* output = m_targets.outputs.at(m_cursor.wlr()->x, m_cursor.wlr()->y);
    // A press on a modal scratchpad's backdrop dismisses it.
    if (ScratchpadManager& scratchpads = m_targets.desktop.scratchpads; scratchpads.pads().modalOn(output)) {
      scratchpads.dismissOn(output);
    }
    m_targets.focus.refocusExplicit(output);
  }

} // namespace umbriel
