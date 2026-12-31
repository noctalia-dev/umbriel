#include "focus/focus_manager.h"

#include "config/config.h"
#include "core/log.h"
#include "core/seat_focus.h"
#include "core/session_state.h"
#include "layer/layer_surface.h"
#include "layer/layer_surfaces.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "view/registry.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <algorithm>
#include <utility>

namespace umbriel {

  namespace {
    constexpr Logger kLog("focus");

    constexpr std::string_view focusReasonName(FocusReason reason) {
      switch (reason) {
      case FocusReason::Directional:
        return "directional";
      case FocusReason::MinimizeHandoff:
        return "minimize-handoff";
      case FocusReason::PointerPress:
        return "pointer-press";
      case FocusReason::PointerHover:
        return "pointer-hover";
      case FocusReason::PointerScene:
        return "pointer-scene";
      case FocusReason::Grab:
        return "grab";
      case FocusReason::DragDrop:
        return "drag-drop";
      case FocusReason::Gesture:
        return "gesture";
      case FocusReason::Startup:
        return "startup";
      case FocusReason::Refocus:
        return "refocus";
      case FocusReason::XdgActivation:
        return "xdg-activation";
      case FocusReason::ForeignActivation:
        return "foreign-activation";
      }
      return "unknown";
    }

    View* tiledViewAtLayoutPoint(Workspace& workspace, double lx, double ly) {
      for (const Column& column : workspace.layout().columns()) {
        for (View* candidate : column.views) {
          if (candidate == nullptr
              || !candidate->mapped()
              || !candidate->placement().tiled()
              || hiddenTab(column, candidate)) {
            continue;
          }
          const wlr_box target = workspace.projection().tiledBox(candidate);
          if (target.width > 0 && target.height > 0 && wlr_box_contains_point(&target, lx, ly)) {
            return candidate;
          }
        }
      }
      return nullptr;
    }
  } // namespace

  FocusManager::FocusManager(
      SessionContext session, const DesktopOutputs& outputs, Desktop desktop, wl_event_loop* loop, PointerHooks pointer
  )
      : m_session(session), m_outputs(outputs), m_desktop(desktop), m_pointer(std::move(pointer)),
        m_hoverRaise(loop, [this] { applyHoverRaise(); }) {}

  bool FocusManager::frozen() const { return m_session.state.hidden() || m_session.state.stopping(); }

  void FocusManager::focusView(View* view, FocusReason reason) {
    if (view == nullptr || frozen()) {
      return;
    }
    // Workspace, MRU and reveal follow the placement root. The actual target decides who takes the keyboard.
    View* seatTarget = view->attachment().inputDelegate();
    view = view->attachment().root();

    if (!seatTarget->role().acceptsKeyboardFocus()) {
      return;
    }
    // PointerHover gate: reject focus entirely when revealing would exceed the configured max scroll fraction. Must run
    // before any side effects (MRU, seat focus) so an over-limit hover focuses nothing.
    if (reason == FocusReason::PointerHover && view->placement().tiled()) {
      if (Workspace* workspace = view->workspace()) {
        const auto& maxScroll = config().input.focus.followsMouseMaxScroll;
        if (maxScroll && workspace->scrollFractionToReveal(view) > *maxScroll) {
          return;
        }
      }
    }

    cancelHoverRaise();

    // Focusing a window shows it.
    if (view->minimize().minimized()) {
      view->minimize().set(false);
    }

    if (Workspace* workspace = view->workspace()) {
      if (WorkspaceGroup* group = workspace->group();
          group != nullptr && !view->placement().pinned() && !workspace->active()) {
        const char* appId = view->role().appId() != nullptr ? view->role().appId() : "";
        // A group without a live output still has to activate; only the log's output name degrades.
        const DesktopOutput* output = group->output();
        const char* outputName = output != nullptr && output->wlr() != nullptr ? output->wlr()->name : "<none>";
        const std::string_view current =
            group->active() != nullptr ? std::string_view(group->active()->name()) : std::string_view("<none>");
        kLog.debug(
            "workspace switch trigger=focus reason={} app_id='{}' output='{}' from='{}' to='{}'",
            focusReasonName(reason), appId, outputName, current, workspace->name()
        );
        // Switching away takes a scratchpad shown over the workspace with it, as a workspace switch does.
        if (!m_desktop.scratchpads.pads().stickyOn(group->output())) {
          m_desktop.scratchpads.dismissOn(group->output());
        }
        group->activate(workspace);
      }
    }
    if (!view->onActiveWorkspace() && !view->placement().pinned()) {
      return;
    }
    m_desktop.scratchpads.noteFocus(view);

    View* previous = View::fromSurface(m_session.seat.surface());
    // Read the rule before changing activation: a match.is_focused rule stops matching as soon as focus moves.
    const bool leavingConfinement = previous != nullptr && previous != seatTarget && previous->rules().confinePointer();
    m_desktop.views.promote(view);
    view->activation().acknowledgeAttention();
    // An attached X11 utility takes the seat in its owner's place and carries its own request.
    seatTarget->activation().acknowledgeAttention();

    if (reason == FocusReason::XdgActivation || reason == FocusReason::ForeignActivation) {
      view->fullscreen().applyDeferredExit();
    }
    // IPC or a taskbar picking a tile under a fullscreen tile shows it. Mapping, refocus, and application activation
    // leave the fullscreen alone.
    if (Workspace* workspace = view->workspace(); workspace != nullptr && reason == FocusReason::ForeignActivation) {
      workspace->tilePicked(*view);
    }

    // Hover can focus without raising, or defer the raise until the pointer dwells. Refocus has its own raise policy.
    const bool followsPointer = reason == FocusReason::PointerHover || reason == FocusReason::PointerScene;
    const auto& focus = config().input.focus;
    const bool delayedRaise = followsPointer && focus.hoverRaises && focus.hoverRaiseDelayMs > 0;
    const bool raise = followsPointer    ? focus.hoverRaises && !delayedRaise
        : reason == FocusReason::Refocus ? focus.refocusRaises
                                         : reason != FocusReason::MinimizeHandoff;
    m_lastRaise = raise;
    // A focus choice made after a scene change outranks the pending refocus of the window under the pointer.
    if (reason != FocusReason::PointerScene) {
      m_pointer.cancelSceneRefocus();
    }
    // Keep workspace focus while exclusive layer-shell holds the seat; refocus applies it later. focus() also returns
    // the seat to a layer that was uncovered by a fullscreen window leaving, and clears the previous window's
    // activation chrome. Overview owns the seat the same way, but keeps the chrome so card borders track the focused
    // window; the keyboard enter replays when it closes.
    const bool overviewActive = m_desktop.overview.active();
    if (LayerSurface* layer = m_desktop.layers.exclusiveKeyboard()) {
      layer->focus();
      // The workspace focus set below reaches the keyboard only through the pointer output's workspace, so remember
      // the choice for refocus() when the layer releases the seat.
      m_deferredView = view;
      m_deferredReason = reason;
    } else {
      m_deferredView = nullptr;
      seatTarget->activation().focus(!overviewActive, raise);
    }
    Workspace* workspace = view->workspace();
    if (workspace != nullptr && (!view->placement().pinned() || workspace->active())) {
      workspace->setFocusedView(view, raise, !followsPointer);
    }
    if (delayedRaise && !overviewActive && m_deferredView == nullptr) {
      m_hoverRaise.start(view);
    }
    m_outputs.presentationChanged();
    if (overviewActive) {
      m_desktop.overview.onFocusChanged();
    }
    // Pointer presses, compositor grabs, and completed gestures already align focus with their target. Keyboard and
    // activation-driven focus can instead replace the scene beneath a stationary pointer, so let the next eligible
    // hover refresh it once.
    if (!followsPointer
        && reason != FocusReason::PointerPress
        && reason != FocusReason::Grab
        && reason != FocusReason::DragDrop
        && reason != FocusReason::Gesture) {
      if (leavingConfinement) {
        m_pointer.releaseRuleConfinement(*previous);
      } else {
        m_pointer.invalidateHover();
      }
    }

    // Derive reveal policy from the focus reason.
    if (workspace == nullptr || !view->placement().tiled()) {
      return;
    }
    switch (reason) {
    case FocusReason::Directional:
    case FocusReason::MinimizeHandoff:
    case FocusReason::PointerPress:
    case FocusReason::PointerHover:
    case FocusReason::DragDrop:
    case FocusReason::Startup:
    case FocusReason::Refocus:
    case FocusReason::XdgActivation:
    case FocusReason::ForeignActivation:
      workspace->activateFocusedColumn();
      workspace->markArrange(true);
      break;
    case FocusReason::Grab:
      // No reveal: the grab is about to move/detach the tile; revealing would
      // shift computed grab offsets and cause a visual jump.
      break;
    case FocusReason::Gesture:
      // No reveal: the finger already chose where the strip rests, and a reveal
      // would drag it somewhere else on release.
      break;
    case FocusReason::PointerScene:
      // No reveal: scrolling the strip would put another window under the stationary pointer and focus that one next.
      break;
    }
  }

  void FocusManager::applyHoverRaise() {
    View* view = m_hoverRaise.view();
    const auto& focus = config().input.focus;
    if (view == nullptr
        || !focus.followsMouseEnabled()
        || !focus.hoverRaises
        || focus.hoverRaiseDelayMs == 0
        || !view->mapped()
        || view->minimize().minimized()) {
      cancelHoverRaise();
      return;
    }
    View* hovered = m_pointer.hoverTarget();
    if (hovered == nullptr || hovered->attachment().root() != view) {
      return;
    }
    View* seatTarget = hovered->attachment().inputDelegate();
    if (seatWindow() != seatTarget
        || !seatTarget->activation().activated()
        || !seatTarget->role().acceptsKeyboardFocus()) {
      return;
    }

    // Raise the already focused window without replaying keyboard focus, MRU promotion or layout reveal.
    cancelHoverRaise();
    m_lastRaise = true;
    seatTarget->stacking().raise();
    if (Workspace* workspace = view->workspace();
        workspace != nullptr && (!view->placement().pinned() || workspace->active())) {
      workspace->setFocusedView(view, true, false);
    }
    m_outputs.presentationChanged();
  }

#if UMBRIEL_HAS_XWAYLAND
  void FocusManager::xwaylandHintsChanged(View* view) {
    if (view->mapped()
        && !view->role().acceptsKeyboardFocus()
        && view->role().surface() != nullptr
        && m_session.seat.surface() == view->role().surface()) {
      clearKeyboardFocus();
      refocus();
    }
  }
#endif

  void FocusManager::restoreActivatedViewKeyboardFocus() {
    if (frozen() || m_desktop.layers.exclusiveKeyboard() != nullptr) {
      return;
    }
    // A pointer drag clears normal pointer focus even when keyboard focus returns to the same activated view. The
    // synthetic motion after release must still get one chance to select the drop target under the cursor.
    m_pointer.invalidateHover();
    View* seatFocused = View::fromSurface(m_session.seat.surface());
    for (const auto& entry : m_desktop.views.all()) {
      if (entry->mapped()
          && entry->activation().activated()
          && (entry->onActiveWorkspace() || entry->placement().pinned())) {
        if (entry.get() == seatFocused) {
          return;
        }
        focusView(entry.get(), FocusReason::DragDrop);
        return;
      }
    }
  }

  void FocusManager::refreshLayerFocus(DesktopOutput* output) {
    if (frozen() || m_desktop.overview.active()) {
      return;
    }
    LayerSurface* focused = LayerSurface::fromSurface(m_session.seat.surface());
    if (focused != nullptr && focused->exclusiveKeyboard()) {
      return;
    }
    if (LayerSurface* exclusive = m_desktop.layers.exclusiveKeyboard()) {
      exclusive->focus();
      return;
    }
    if (focused == nullptr || focused->output() != output || focused->acceptsKeyboard()) {
      return;
    }
    if (m_desktop.scratchpads.pads().modalOn(output) && m_desktop.scratchpads.focusOn(output)) {
      return;
    }
    const WorkspaceGroup* group = m_desktop.workspaces.groupOn(output);
    Workspace* workspace = group != nullptr ? group->active() : nullptr;
    View* target = workspace != nullptr ? workspace->focusedView() : nullptr;
    if (target != nullptr
        && target->mapped()
        && !target->minimize().minimized()
        && target->attachment().inputDelegate()->role().acceptsKeyboardFocus()) {
      // The pan already placed the viewport; returning the seat must not reveal the remembered column.
      focusView(target, FocusReason::Gesture);
    } else {
      clearKeyboardFocus();
    }
  }

  bool FocusManager::retainCurrentKeyboardFocus() {
    if (m_desktop.overview.active()) {
      return false;
    }

    wlr_surface* focusedSurface = m_session.seat.surface();
    if (focusedSurface == nullptr || !focusedSurface->mapped) {
      return false;
    }

    const auto outputIsUsable = [this](DesktopOutput* output) {
      return output != nullptr
          && output->wlr()->enabled
          && wlr_output_layout_get(m_outputs.layout(), output->wlr()) != nullptr;
    };

    if (View* view = View::fromSurface(focusedSurface)) {
      // A window with a dialog attached hands the keyboard to the dialog instead of keeping it.
      if (!view->mapped()
          || !view->role().acceptsKeyboardFocus()
          || view->attachment().blocked()
          || (view->attachment().utility() && (!view->presented() || view->attachment().root()->layoutCovered()))
          || view->attachment().root()->minimize().minimized()
          || (!view->onActiveWorkspace() && !view->placement().pinned())) {
        return false;
      }

      DesktopOutput* output = nullptr;
      if (m_desktop.scratchpads.contains(view)) {
        output = m_desktop.scratchpads.outputFor(view);
      } else if (Workspace* workspace = view->workspace(); workspace != nullptr && workspace->group() != nullptr) {
        output = workspace->group()->output();
      } else if (view->placement().pinned()) {
        output = view->currentOutput();
      }
      if (!outputIsUsable(output)) {
        return false;
      }

      // The seat surface is already correct. Refresh only the owner's chrome
      // and stacking so a popup or input grab keeps the exact focused surface.
      view->activation().focus(false, m_lastRaise);
      if (Workspace* workspace = view->workspace();
          workspace != nullptr && (!view->placement().pinned() || workspace->active())) {
        workspace->setFocusedView(view->attachment().root(), m_lastRaise, false);
      }
      m_outputs.presentationChanged();
      return true;
    }

    if (LayerSurface* layer = LayerSurface::fromSurface(focusedSurface);
        layer != nullptr && layer->acceptsKeyboard() && outputIsUsable(layer->output())) {
      // Preserve an on-demand layer and any popup grab it currently owns.
      deactivateViews(nullptr);
      m_outputs.presentationChanged();
      return true;
    }
    return false;
  }

  void FocusManager::refocus() {
    if (frozen()) {
      return;
    }
    if (LayerSurface* layer = m_desktop.layers.exclusiveKeyboard()) {
      wlr_surface* focusedSurface = m_session.seat.surface();
      if (focusedSurface != nullptr && focusedSurface->mapped && LayerSurface::fromSurface(focusedSurface) == layer) {
        // Infrastructure changes must not replace this layer's popup with its
        // root surface. Explicit interactions still call focus() directly.
        deactivateViews(nullptr);
        m_outputs.presentationChanged();
        return;
      }
      layer->focus();
      return;
    }
    // A window chosen under a released exclusive layer wins over the pointer output's workspace focus, unless a
    // window took the keyboard meanwhile.
    if (View::fromSurface(m_session.seat.surface()) == nullptr) {
      if (View* deferred = takeDeferredView()) {
        focusView(deferred, m_deferredReason);
        return;
      }
    }
    if (retainCurrentKeyboardFocus()) {
      return;
    }
    if (m_desktop.scratchpads.refocusActive(m_outputs.preferred())) {
      return;
    }
    // Focus that last sat on a scratchpad still visible on the pointer output
    // returns there, e.g. when an exclusive layer releases the seat.
    if (View* view = m_desktop.scratchpads.focusedOn(m_outputs.preferred())) {
      focusView(view);
      return;
    }
    refocusFallback(nullptr);
  }

  void FocusManager::noteSeatHandoffToLayer(View* from) {
    if (from == nullptr) {
      return;
    }
    m_deferredView = from->attachment().root();
    m_deferredReason = FocusReason::Refocus;
  }

  View* FocusManager::takeDeferredView() {
    View* candidate = std::exchange(m_deferredView, nullptr);
    // Keybinds still run under the layer: a window minimized or left on an inactive workspace meanwhile must not be
    // brought back, exactly as retainCurrentKeyboardFocus() would not keep it.
    if (candidate == nullptr
        || !candidate->mapped()
        || !candidate->role().acceptsKeyboardFocus()
        || candidate->attachment().root()->minimize().minimized()
        || (!candidate->onActiveWorkspace() && !candidate->placement().pinned())) {
      return nullptr;
    }
    return candidate;
  }

  FocusManager::ClosingFocus FocusManager::prepareClose(const View& view) const {
    const Workspace* workspace = view.workspace();
    const bool holdsKeyboard = View::fromSurface(m_session.seat.surface()) == &view;
    const wlr_cursor* pointer = m_outputs.pointer();
    ClosingFocus closing{.output = view.currentOutput()};
    if (pointer != nullptr) {
      closing.pointerX = pointer->x;
      closing.pointerY = pointer->y;
    }
    // A pinned window stacks above a modal scratchpad and focusing it leaves the pad up. Closing it hands focus back
    // to the pad, not to the workspace behind it, which would dismiss the pad.
    closing.backToPad = view.placement().pinned()
        && holdsKeyboard
        && !m_desktop.scratchpads.contains(&view)
        && m_desktop.scratchpads.pads().modalOn(closing.output);
    const wlr_fbox presented = view.motion().presentedBox();
    closing.toRevealedTile = workspace != nullptr
        && workspace->focusedView() == &view
        && workspace->active()
        && view.placement().tiled()
        && !view.role().parentRequested()
        && config().input.focus.followsMouseEnabled()
        && !m_session.state.hidden()
        && m_desktop.layers.exclusiveKeyboard() == nullptr
        && !m_desktop.overview.active()
        && holdsKeyboard
        && pointer != nullptr
        && pointer->x >= presented.x
        && pointer->y >= presented.y
        && pointer->x < presented.x + presented.width
        && pointer->y < presented.y + presented.height
        && m_pointer.restingOn() == &view;
    return closing;
  }

  void FocusManager::replaceClosing(View& view, const ClosingFocus& closing) {
    // A pad that cannot take the keyboard leaves it to the replacement below, as without the pad.
    const bool padTookFocus = closing.backToPad && m_desktop.scratchpads.focusOn(closing.output);
    // Choose the layout neighbor while the view still belongs to the layout. Waiting for destroy loses that position.
    // It remains the fallback when the pointer did not belong to the closing tile or no survivor takes its place.
    Workspace* workspace = view.workspace();
    if (workspace == nullptr || workspace->focusedView() != &view) {
      return;
    }
    View* replacement = workspace->focusMemory().successorOf(&view);
    if (replacement == nullptr) {
      workspace->setFocusedView(nullptr);
      return;
    }
    // The layout judges the pair once this column is gone, so the reveal this unblocks may only fit the survivor.
    workspace->noteRemovalOfFocusedColumn(workspace->layout().columnOf(&view));
    if (view.placement().tiled()) {
      workspace->deferFocusChrome();
    }
    if (workspace->active()
        && View::fromSurface(m_session.seat.surface()) == &view
        && !m_session.state.hidden()
        && !padTookFocus) {
      focusView(replacement, view.placement().tiled() ? FocusReason::Directional : FocusReason::Refocus);
    } else {
      workspace->setFocusedView(replacement);
    }
  }

  void FocusManager::focusRevealedTile(Workspace& workspace, const ClosingFocus& closing) {
    if (!closing.toRevealedTile) {
      return;
    }
    // The scene may still be animating from its old geometry. Arrange now, then read the authoritative layout targets
    // once so compositor motion cannot produce a chain of hover focus changes.
    workspace.flushArrange();
    View* replacement = tiledViewAtLayoutPoint(workspace, closing.pointerX, closing.pointerY);
    if (replacement != nullptr && workspace.focusedView() != replacement) {
      focusView(replacement, FocusReason::PointerHover);
    }
  }

  void FocusManager::forgetView(View* view) {
    if (m_hoverRaise.view() == view) {
      cancelHoverRaise();
    }
    if (m_deferredView == view) {
      m_deferredView = nullptr;
    }
  }

  void FocusManager::refocus(DesktopOutput* preferred) {
    // If a scratchpad is open and it already has focus, don't steal it.
    auto* surface = m_session.seat.surface();
    auto* focused = View::fromSurface(surface);
    if (preferred != nullptr
        && surface != nullptr
        && surface->mapped
        && focused != nullptr
        && focused->mapped()
        && focused->onActiveWorkspace()
        && m_desktop.scratchpads.contains(focused)
        && m_desktop.scratchpads.outputFor(focused) == preferred) {
      return;
    }
    DesktopOutput* scratchpadOutput = preferred != nullptr ? preferred : m_outputs.preferred();
    if (m_desktop.scratchpads.refocusActive(scratchpadOutput)) {
      return;
    }
    refocusExplicit(preferred);
  }

  void FocusManager::refocusExplicit(DesktopOutput* preferred) {
    if (frozen()) {
      return;
    }
    DesktopOutput* output = preferred != nullptr ? preferred : m_outputs.preferred();
    // A modal scratchpad owns its output's input, so explicit focus lands in it rather than behind it.
    if (m_desktop.layers.exclusiveKeyboard() == nullptr
        && m_desktop.scratchpads.pads().modalOn(output)
        && m_desktop.scratchpads.focusOn(output)) {
      return;
    }
    m_desktop.scratchpads.workspaceFocused(output);
    if (LayerSurface* layer = m_desktop.layers.exclusiveKeyboard()) {
      layer->focus();
      return;
    }

    refocusFallback(preferred);
  }

  void FocusManager::refocusFallback(DesktopOutput* preferred) {
    const auto focusMappedOn = [this](DesktopOutput* output) -> bool {
      const WorkspaceGroup* group = m_desktop.workspaces.groupOn(output);
      Workspace* workspace = group != nullptr ? group->active() : nullptr;
      if (workspace == nullptr) {
        return false;
      }
      if (View* focused = workspace->focusedView(); focused != nullptr
          && focused->mapped()
          && focused->onActiveWorkspace()
          && !focused->minimize().minimized()
          && focused->attachment().inputDelegate()->role().acceptsKeyboardFocus()) {
        focusView(focused, FocusReason::Refocus);
        return true;
      }
      for (const auto& entry : m_desktop.views.placementRoots()) {
        if (entry->mapped()
            && !entry->minimize().minimized()
            && entry->workspace() == workspace
            && entry->attachment().inputDelegate()->role().acceptsKeyboardFocus()) {
          focusView(entry.get(), FocusReason::Refocus);
          return true;
        }
      }
      // A scratchpad shown over an empty workspace is all that is left to focus there.
      return m_desktop.scratchpads.focusOn(output);
    };

    if (preferred != nullptr) {
      if (focusMappedOn(preferred)) {
        return;
      }
      // Empty workspace on this output: clear focus instead of highlighting another display.
      clearKeyboardFocus();
      return;
    }

    DesktopOutput* underCursor = m_outputs.preferred();
    if (focusMappedOn(underCursor)) {
      return;
    }
    // Stay on the pointer's output: never steal focus onto another display when
    // this one has no mapped window (closing the last window on DP-1, empty WS, …).
    clearKeyboardFocus();
  }

  void FocusManager::deactivateViews(View* except) {
    if (m_hoverRaise.view() != nullptr && m_hoverRaise.view()->attachment().inputDelegate() != except) {
      cancelHoverRaise();
    }
    for (const auto& entry : m_desktop.views.all()) {
      if (entry.get() == except || !entry->mapped()) {
        continue;
      }
      if (entry->role().scheduledActivated()) {
        entry->role().setActivated(false);
      }
      entry->focusChrome().setFocused(false);
      entry->activation().set(false);
    }
  }

  void FocusManager::clearKeyboardFocus() {
    deactivateViews(nullptr);
    wlr_seat* seat = m_session.seat.seat();
    // Overview and other compositor-owned states must not leave an xdg popup
    // grab intercepting both this clear and the later focus restoration. Keep
    // an active data-device drag intact because its completion performs an
    // explicit focus replay.
    if (seat->drag == nullptr && wlr_seat_keyboard_has_grab(seat)) {
      wlr_seat_keyboard_end_grab(seat);
    }
    m_session.seat.clear();
    m_outputs.presentationChanged();
  }

  void FocusManager::clearNormalFocus() {
    // A lock takes the whole seat, so the pointer goes too. Everything else is
    // the same teardown as clearKeyboardFocus.
    m_pointer.clearFocusOverridingGrab();
    clearKeyboardFocus();
  }

  void FocusManager::claimFromCoveredLayer(View& view) {
    const LayerSurface* layer = LayerSurface::fromSurface(m_session.seat.surface());
    if (layer != nullptr && layer->output() == view.currentOutput() && !layer->acceptsKeyboard()) {
      focusView(&view);
    }
  }

  View* FocusManager::seatWindow() const { return View::fromSurface(m_session.seat.surface()); }

  DesktopOutput* FocusManager::output() const {
    if (const View* view = seatWindow();
        view != nullptr && view->workspace() != nullptr && view->workspace()->group() != nullptr) {
      return view->workspace()->group()->output();
    }
    const LayerSurface* layer = LayerSurface::fromSurface(m_session.seat.surface());
    return layer != nullptr ? layer->output() : nullptr;
  }

  View* FocusManager::scratchpadWindow() const {
    View* view = seatWindow();
    return view != nullptr && m_desktop.scratchpads.contains(view) ? view : nullptr;
  }

  bool FocusManager::scratchpadHoldsFocus() const {
    return scratchpadWindow() != nullptr
        || (seatWindow() == nullptr && !m_desktop.scratchpads.pads().activeOn(m_outputs.preferred()).empty());
  }

  View* FocusManager::window() const {
    if (View* view = seatWindow()) {
      return view;
    }
    if (scratchpadHoldsFocus()) {
      return nullptr;
    }
    Workspace* workspace = m_desktop.workspaces.active();
    return workspace != nullptr ? workspace->focusedView() : nullptr;
  }

} // namespace umbriel
