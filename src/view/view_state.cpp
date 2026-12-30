#include "config/config.h"
#include "core/log.h"
#include "input/cursor.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "layout/scrolling.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/effect_registry.h"
#include "scene/surface_blur.h"
#include "server/server.h"
#include "view/foreign_toplevel.h"
#include "view/view.h"
extern "C" {
#include <umbrielfx/render/effect.h>
}
#include "view/maximize.h"
#include "view/size_hints.h"
#include "view/view_internal.h"
// clang-format off
#include <algorithm>
#include <cassert>
#include "wlr.h"
// clang-format on
#include "workspace/workspace.h"
#include "xwayland/xwayland.h"

namespace umbriel {
  namespace {
    constexpr Logger kLog("view");
    // Orders minimized windows across the session so the latest one can be restored first.
    uint64_t gNextMinimizeSerial = 0;
    // xdg_toplevel.wm_capabilities; the installed protocol headers only carry the enum, not the event version.
    constexpr int kXdgWmCapabilitiesSinceVersion = 5;
  } // namespace

  void View::onRequestMove(wl_listener* listener, void* data) {
    View* self = wl_container_of(listener, self, m_requestMove);
    self->handleRequestMove(data);
  }

  void View::onRequestResize(wl_listener* listener, void* data) {
    View* self = wl_container_of(listener, self, m_requestResize);
    self->handleRequestResize(data);
  }

  void View::onRequestMaximize(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_requestMaximize);
    self->handleRequestMaximize();
  }

  void View::onRequestMinimize(wl_listener* listener, void* data) {
    View* self = wl_container_of(listener, self, m_requestMinimize);
    self->handleRequestMinimize(data);
  }

  void View::onAcceptClientMaximizeRequests(void* data) {
    auto* self = static_cast<View*>(data);
    self->m_acceptClientMaximizeIdle = nullptr;
    if (!self->m_mapped || self->m_acceptClientMaximizeRequests) {
      return;
    }
    // Clients such as kitty restore maximize just after their first frame. Keep the gate closed until the client
    // acknowledges the configure that carries the opening layout.
    if (self->m_toplevel != nullptr) {
      const wlr_xdg_surface* surface = self->m_toplevel->base;
      if (surface->configure_idle != nullptr || !wl_list_empty(&surface->configure_list)) {
        self->m_acceptClientMaximizeSerial = surface->scheduled_serial;
        return;
      }
    }
    self->m_acceptClientMaximizeRequests = true;
  }

  void View::onRequestFullscreen(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_requestFullscreen);
    self->handleRequestFullscreen();
  }

  void View::onSetParent(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_setParent);
    self->handleSetParent();
  }

  void View::handleRequestMove(void* data) {
    if (!config().input.clientWindowDrag) {
      return;
    }
    if (m_toplevel == nullptr) {
      m_server->cursor()->grab().beginClientMove(this, nullptr, 0);
      return;
    }
    auto* event = static_cast<wlr_xdg_toplevel_move_event*>(data);
    m_server->cursor()->grab().beginClientMove(this, event->seat, event->serial);
  }

  void View::handleRequestResize(void* data) {
    if (attachedUtility()) {
      return;
    }
    if (m_toplevel == nullptr) {
      m_server->cursor()->grab().beginClientResize(
          this, nullptr, 0, static_cast<wlr_xwayland_resize_event*>(data)->edges
      );
      return;
    }
    auto* event = static_cast<wlr_xdg_toplevel_resize_event*>(data);
    m_server->cursor()->grab().beginClientResize(this, event->seat, event->serial, event->edges);
  }

  void View::setMaximized(bool maximized, bool animate) {
    if (m_tiled && m_workspace != nullptr) {
      m_floatingMaximized = false;
      if (m_maximizedToEdges) {
        setMaximizedToEdges(false);
      }
      m_workspace->setColumnFullWidth(*this, maximized, animate);
      updateForeignState();
      return;
    }

    if (maximized || m_floatingMaximized || scheduledMaximized()) {
      resetResizePhysics();
    }
    // Record the target before cancelSizeAnimation synchronizes the current presentation back through the workspace.
    m_floatingMaximized = maximized;
    m_remaximizeOnTile = maximized;
    const bool animateFloating = animate && m_workspace != nullptr;
    if (!animateFloating) {
      cancelSizeAnimation();
    }
    const bool wasMaximized = scheduledMaximized();
    if (maximized && !wasMaximized) {
      // Capture where the float is heading, not where it currently sits.
      // Dropping fullscreen queues a configure and starts a move, so
      // base->geometry still holds the fullscreen size and the scene node is
      // mid-flight from the fullscreen origin. Restoring from either would
      // strand the float at output size with no way back.
      const auto [restoreWidth, restoreHeight] = floatingSize();
      clearFloatingSizeRequest();
      m_maximizeRestoreBox.reset();
      if (restoreWidth > 0 && restoreHeight > 0) {
        m_maximizeRestoreBox = {
            .x = layoutTargetX(),
            .y = layoutTargetY(),
            .width = restoreWidth,
            .height = restoreHeight,
        };
      }

      placeFloatingMaximized(floatingMaximizedBox(floatingUsableArea()), animateFloating);
    } else if (!maximized && wasMaximized && m_maximizeRestoreBox) {
      const wlr_box restore = *m_maximizeRestoreBox;
      requestFloatingSize(restore.width, restore.height);
      if (animateFloating) {
        beginResizeAnimation(restore.width, restore.height);
        animateTo(restore.x, restore.y);
      } else {
        setPosition(restore.x, restore.y);
      }
      m_maximizeRestoreBox.reset();
    } else if (maximized) {
      // Maximize and maximize-to-edges fill different boxes, so a float switching between them is refit.
      placeFloatingMaximized(floatingMaximizedBox(floatingUsableArea()), false);
    }
    setMaximizedState(maximized);
    if (!sizeAnimating()) {
      syncFloatingSurfaceClip();
    }
    updateForeignState();
  }

  void View::placeFloatingMaximized(const wlr_box& box, bool animate) {
    if (box.width <= 0 || box.height <= 0) {
      return;
    }
    m_floatingMaximizedBox = box;
    requestFloatingSize(box.width, box.height);
    if (animate) {
      beginResizeAnimation(box.width, box.height);
      animateTo(box.x, box.y);
    } else {
      setPosition(box.x, box.y);
    }
  }

  bool View::setMaximizedForDrop(std::optional<FloatingPoint> restoreOrigin, bool toEdges) {
    if (!canUseRegionGeometry()) {
      return false;
    }
    // A region placement and a maximization are different placements; the drop picks one.
    clearRegionState();
    const bool wasMaximized = scheduledMaximized();
    if (wasMaximized && m_maximizedToEdges == toEdges) {
      // Already maximized in the requested mode: the drop leaves it that way.
      return true;
    }
    if (toEdges) {
      setMaximizedToEdges(true, true);
    } else {
      if (m_maximizedToEdges) {
        setMaximizedToEdges(false, false);
      }
      setMaximized(true, true);
    }
    if (!wasMaximized && restoreOrigin && m_maximizeRestoreBox) {
      // The normal box is the one the window had before the drag, not where the pointer released it.
      m_maximizeRestoreBox->x = restoreOrigin->x;
      m_maximizeRestoreBox->y = restoreOrigin->y;
    }
    return true;
  }

  void View::refitFloatingMaximized() {
    // A scratchpad window has no workspace: its manager refits it with the box this view computes.
    if (m_tiled || !m_mapped || !m_floatingMaximized || m_workspace == nullptr || scheduledFullscreen()) {
      return;
    }
    if (m_server->cursor()->grab().isDraggingView(this)) {
      return;
    }
    const wlr_box box = floatingMaximizedBox(floatingUsableArea());
    const bool moved = box.x != m_floatingMaximizedBox.x
        || box.y != m_floatingMaximizedBox.y
        || box.width != m_floatingMaximizedBox.width
        || box.height != m_floatingMaximizedBox.height;
    if (moved) {
      resetResizePhysics();
      placeFloatingMaximized(box, false);
      syncFloatingSurfaceClip();
    }
  }

  void View::handleRequestMaximize() {
    if (!roleInitialized()) {
      return;
    }
    // An attached dialog's size is its own, but its placement is its parent's.
    if (attached()) {
      reassertRoleState();
      return;
    }
    if (!m_mapped) {
      if (config().general.honorRestoredMaximize && requestedMaximized()) {
        // Some clients restore maximization only after acknowledging the first
        // configure. Reconfigure before they map a buffer so their first visible
        // content already matches the maximized layout target.
        handleCommit(true);
      } else if (requestedMaximized()) {
        m_consumeRestoredMaximizeRequest = true;
      }
      return;
    }
    if (!m_acceptClientMaximizeRequests) {
      // A mapped request before the opening gate is itself the restore re-assert.
      // Consume it here so no later request inherits the suppression.
      if (!config().general.honorRestoredMaximize && requestedMaximized()) {
        m_consumeRestoredMaximizeRequest = false;
      }
      return;
    }
    // Alone-owned maximize is compositor policy. Clients that closed unmaximized (Firefox) re-assert that after map
    // and would otherwise undo the is_alone default_maximize flash.
    if (m_alone.active && (m_alone.action == AloneAction::Maximize || m_alone.action == AloneAction::MaximizeToEdges)) {
      m_consumeRestoredMaximizeRequest = false;
      if (requestedMaximized() != scheduledMaximized()) {
        setMaximizedState(scheduledMaximized());
      }
      return;
    }
    if (m_consumeRestoredMaximizeRequest && requestedMaximized()) {
      // Drop the opening restore re-assert without granting the client maximize ownership. If the compositor (alone
      // rule, etc.) already maximized, stay there; otherwise re-ack the unmaximized configure.
      m_consumeRestoredMaximizeRequest = false;
      if (!scheduledMaximized()) {
        setMaximizedState(false);
      }
      return;
    }
    m_consumeRestoredMaximizeRequest = false;
    setMaximizedLikeClientRequest(requestedMaximized());
  }

  void View::handleRequestMinimize(void* data) {
    if (!m_mapped) {
      return;
    }
    // xdg-shell only ever asks to minimize; X11 WM_CHANGE_STATE can also ask for NormalState.
    const bool minimize = m_xsurface == nullptr || static_cast<wlr_xwayland_minimize_event*>(data)->minimize;
    if (minimize) {
      requestMinimize();
    } else {
      setMinimized(false);
    }
  }

  bool View::minimizable() const {
    return m_mapped && m_attachedTo == nullptr && !m_tiled && !m_pinned && !m_inScratchpad && m_workspace != nullptr;
  }

  bool View::requestMinimize() {
    if (m_minimized) {
      return true;
    }
    if (!minimizable()
        || scheduledFullscreen()
        || currentFullscreen()
        || m_server->cursor()->grab().isDraggingView(this)
        || m_server->cursor()->grab().isResizingView(this)) {
      return false;
    }
    setMinimized(true);
    return true;
  }

  void View::placementFactsChanged() const {
    if (m_workspace != nullptr) {
      m_workspace->markArrange();
    }
  }

  void View::setMinimized(bool minimized) {
    if (m_minimized == minimized) {
      return;
    }
    const View* keyboardView = View::fromSurface(m_server->seatFocus().surface());
    const bool heldKeyboard = keyboardView != nullptr && keyboardView->placementRoot() == this;
    m_minimized = minimized;
    if (minimized) {
      m_minimizeSerial = ++gNextMinimizeSerial;
    }
    const auto& animation = config().animation;
    if (animation.enabled && animation.windowsMinimize.enabled && minimizable() && m_onActiveWorkspace) {
      beginMinimizeFade();
    } else {
      endMinimizeFade();
    }
    if (m_sceneTree != nullptr) {
      setNodeEnabled(m_mapped && m_onActiveWorkspace);
    }
    if (m_foreign != nullptr) {
      m_foreign->setMinimized(minimized);
    }
    if (m_xsurface != nullptr) {
      wlr_xwayland_surface_set_minimized(m_xsurface, minimized);
    }
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onViewPresentationChanged(this);
    }
    m_server->stateEvents().changed(StateEvent::Windows);
    m_server->cursor()->invalidateHoverFocus();
    if (!minimized || m_workspace == nullptr) {
      return;
    }
    Workspace* workspace = m_workspace;
    if (workspace->focusedView() == this) {
      if (View* replacement = workspace->focusReplacementForRemoval(this)) {
        if (workspace->active() && !m_server->sessionState().hidden()) {
          workspace->focusAfterMinimize(*replacement);
        } else {
          workspace->setFocusedView(replacement);
        }
      } else {
        workspace->setFocusedView(nullptr);
      }
    }
    if (heldKeyboard) {
      // Nothing else on the workspace took the keyboard, so clear it rather than leave it on a hidden window.
      keyboardView = View::fromSurface(m_server->seatFocus().surface());
      if (keyboardView != nullptr && keyboardView->placementRoot() == this) {
        m_server->focus().refocus(workspace->group() != nullptr ? workspace->group()->output() : nullptr);
      }
    }
    m_server->cursor()->refocusAfterSceneChange();
  }

  void View::syncMinimizeEligibility() {
    if (!m_mapped) {
      return;
    }
    const bool eligible = minimizable();
    if (m_minimized && !eligible) {
      setMinimized(false);
    }
    syncTitleBarButtons();
    if (m_toplevel == nullptr
        || !m_toplevel->base->initialized
        || wl_resource_get_version(m_toplevel->resource) < kXdgWmCapabilitiesSinceVersion) {
      return;
    }
    const uint32_t caps = m_toplevel->scheduled.wm_capabilities;
    const uint32_t wanted =
        eligible ? caps | WLR_XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE : caps & ~WLR_XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE;
    if (wanted != caps) {
      wlr_xdg_toplevel_set_wm_capabilities(m_toplevel, wanted);
    }
  }

  void View::setMaximizedToEdges(bool maximized, bool animate, bool reveal) {
    if (!maximized) {
      m_restoreMaximizedToEdges = false;
    }
    if (!roleInitialized() || maximized == m_maximizedToEdges) {
      return;
    }
    const bool maximizingTile = maximized && m_tiled && m_workspace != nullptr;
    if (maximizingTile && !m_workspace->mayCover(*this)) {
      // In Dwindle and Master it would cover the other tiles, and a tile never covers the focused one.
      setMaximizedState(false);
      return;
    }
    // Resuming after fullscreen continues the same fill, even for an opener without a saved position
    // (see focus/unfocused_opening_reveal).
    if (maximizingTile && reveal && !m_restoreMaximizedToEdges) {
      m_workspace->rememberStripRest(*this);
    }
    resetResizePhysics();
    const bool leavingFullscreen = maximized && scheduledFullscreen();
    if (leavingFullscreen) {
      setFullscreen(false, FullscreenExitLayout::DeferToCaller);
    }
    if (m_tiled || !animate) {
      cancelSizeAnimation();
    }

    m_maximizedToEdges = maximized;
    const bool arrangeOnEntry = maximizingTile && animate && !leavingFullscreen;
    if (arrangeOnEntry) {
      // Take over the presentation before the state change can show the new width (see animation/maximize_to_edges).
      m_workspace->presentTileChange(*this, Workspace::ArrangeTiming::Now, true, reveal);
    }
    bool columnFullWidth = false;
    if (!maximized && m_tiled && m_workspace != nullptr && !scheduledFullscreen()) {
      const int column = m_workspace->layout().columnOf(this);
      columnFullWidth = column >= 0 && m_workspace->layout().isFullWidth(column);
    }
    // A deferred fullscreen exit needs its final size in the pending configure.
    const bool arrangeNow = !arrangeOnEntry && ((animate && m_tiled) || leavingFullscreen);
    if (m_tiled) {
      // The arrange below starts its motion from the box on screen (see animation/maximize_to_edges).
      setMaximizedState(maximized || columnFullWidth, /*present=*/!arrangeNow);
    } else {
      setMaximized(maximized, animate);
    }
    showDecorations(!maximized && !scheduledFullscreen());
    if (m_workspace != nullptr && !arrangeOnEntry) {
      // Restore after the title bar rules apply (see layout/maximize_vertical_title_bar).
      const auto timing = arrangeNow ? Workspace::ArrangeTiming::Now : Workspace::ArrangeTiming::NextFrame;
      m_workspace->presentTileChange(*this, timing, animate, reveal);
    }
    updateForeignState();
    refreshStateRuleEffects();
  }

  void View::toggleMaximizedToEdges() { setMaximizedToEdges(!m_maximizedToEdges); }

  void View::toggleMaximized() { setMaximized(m_tiled ? !scheduledMaximized() : !m_floatingMaximized); }

  void View::setMaximizedLikeClientRequest(bool maximized) {
    if (!maximized && m_maximizedToEdges) {
      setMaximizedToEdges(false);
      return;
    }
    // The one implementation of the client-request target policy, shared by
    // handleRequestMaximize and the pointer gesture: tiled and stacking windows
    // honor the workspace's client_maximize. Floats above tiled layouts keep the
    // default behavior. The gesture passes the direction explicitly because it
    // computes the opposite of the current state at its second press.
    if (m_workspace != nullptr
        && (m_tiled || m_workspace->layoutMode() == LayoutMode::Stacking)
        && maximizeRequestTargetsEdges(
            maximized, m_maximizedToEdges, m_workspace->layoutConfig().clientMaximize == ClientMaximize::Edges
        )) {
      setMaximizedToEdges(maximized);
      return;
    }
    setMaximized(maximized);
  }

  void View::restoreMaximizedForMove() {
    // Fullscreen temporarily covers an underlying floating-maximized state.
    // Moving the fullscreen surface must not consume the state that should be
    // revealed when fullscreen ends.
    if (scheduledFullscreen() || currentFullscreen()) {
      return;
    }
    if (m_maximizedToEdges) {
      setMaximizedToEdges(false, false);
    } else if (m_floatingMaximized) {
      setMaximized(false, false);
    }
  }

  void View::dropMaximizedForResize() {
    if (m_tiled || !roleInitialized()) {
      return;
    }
    if (!m_maximizedToEdges && !m_floatingMaximized) {
      return;
    }
    // Not setMaximized(false)/setMaximizedToEdges(false): those replay the restore box and would undo the size the
    // caller is about to request.
    cancelSizeAnimation();
    const bool wasEdges = m_maximizedToEdges;
    m_maximizedToEdges = false;
    m_floatingMaximized = false;
    m_remaximizeOnTile = false;
    m_restoreMaximizedToEdges = false;
    m_maximizeRestoreBox.reset();
    setMaximizedState(false);
    if (wasEdges) {
      showDecorations(!scheduledFullscreen());
    }
    updateForeignState();
    refreshStateRuleEffects();
  }

  DesktopOutput* View::requestedFullscreenOutput() const {
    if (m_toplevel == nullptr || !m_toplevel->requested.fullscreen) {
      return nullptr;
    }
    DesktopOutput* output = DesktopOutput::from(m_toplevel->requested.fullscreen_output);
    if (output == nullptr || wlr_output_layout_get(m_server->desktopOutputs().layout(), output->wlr()) == nullptr) {
      return nullptr;
    }
    return output;
  }

  void View::handleRequestFullscreen() {
    if (!roleInitialized()) {
      return;
    }
    kLog.debug(
        "request_fullscreen '{}' [{}]: {}", appId() != nullptr ? appId() : "?", static_cast<const void*>(this),
        requestedFullscreen()
    );

    const bool requested = requestedFullscreen();
    if (attached()) {
      reassertRoleState();
      return;
    }
    if (m_windowedFullscreen) {
      // A video player's own fullscreen button stays in the tile; its exit leaves windowed fullscreen.
      setWindowedFullscreen(requested);
      return;
    }
    if (!m_mapped) {
      handleCommit(true);
      return;
    }
    if (requested && !scheduledFullscreen() && resolvedRules().windowedFullscreen.value_or(false)) {
      setWindowedFullscreen(true);
      return;
    }
    if (!requested && scheduledFullscreen() && m_xCompositorFullscreen) {
      kLog.debug("request_fullscreen denied for compositor-owned X11 '{}'", appId() != nullptr ? appId() : "?");
      reassertRoleState();
      return;
    }
    bool movedOutput = false;
    if (DesktopOutput* output = requestedFullscreenOutput(); output != nullptr && !m_inScratchpad) {
      WorkspaceGroup* group = m_server->workspaceInventory().groupOn(output);
      Workspace* destination = group != nullptr ? group->active() : nullptr;
      if (destination != nullptr && destination != m_workspace) {
        const bool activated = scheduledActivated();
        moveToWorkspace(destination);
        movedOutput = m_workspace == destination;
        if (movedOutput && activated) {
          m_server->focus().focusView(this, FocusReason::Directional);
        }
      }
    }
    const FullscreenRequestDisposition disposition =
        m_deferredUnfullscreen.observeClientRequest(requested, scheduledActivated(), scheduledFullscreen());

    if (disposition == FullscreenRequestDisposition::Acknowledge && !movedOutput) {
      // Wine spams set_fullscreen while already fullscreen. Acknowledge without the visible reparent, scroll snap, and
      // arrange churn that a full setFullscreen() would run. Observing this newer request also clears any parked
      // unfullscreen, so activation cannot apply stale client intent.
      reassertRoleState();
      return;
    }

    if (disposition == FullscreenRequestDisposition::Park) {
      // Wine games commonly unfullscreen when they lose focus. Park that request briefly instead of ripping the game
      // out of the fullscreen strip; xdg or foreign activation consumes it, while expiry preserves fullscreen.
      kLog.debug("request_fullscreen parked for deactivated '{}'", appId() != nullptr ? appId() : "?");
      reassertRoleState();
      return;
    }

    // Honor the client's requested state (not a blind toggle).
    setFullscreen(requested);
  }

  void View::handleSetParent() {
    refreshCaptureProtection();
    if (m_xsurface != nullptr) {
      updateUtilityOffset();
      m_server->focus().xwaylandHintsChanged(this);
    }
    if (m_mapped) {
      reconcileAttachment();
      // `match.is_dialog` follows the parent.
      refreshStateRuleEffects();
    }
    if (m_mapped && !attached()) {
      if (inheritScratchpadFromParent(m_tiled)) {
        placeInUsableArea(m_opening.rules.defaultPosition);
        syncOwnedPresentation();
      }
      raiseToTop();
    }
    // The IPC window listing reports the parent.
    m_server->stateEvents().changed(StateEvent::Windows);
  }

  void View::recordOpeningParentRequest(bool parentRequested) {
    // Once mapped, wlroots' normal parent state is authoritative. Retire the
    // opening hint on any later request, especially an explicit null parent.
    m_openingParentRequested = !m_mapped && parentRequested;
  }

  bool View::openingParented() const { return shellParentRequested() || m_openingParentRequested; }

  void View::toggleFullscreen() {
    if (!roleInitialized()) {
      return;
    }
    const bool fullscreen = !scheduledFullscreen();
    m_xCompositorFullscreen = m_xsurface != nullptr && fullscreen;
    setFullscreen(fullscreen);
  }

  void View::toggleWindowedFullscreen() {
    if (!roleInitialized() || attached()) {
      return;
    }
    if (!m_windowedFullscreen && scheduledFullscreen()) {
      setFullscreen(false);
    }
    setWindowedFullscreen(!m_windowedFullscreen);
  }

  void View::setWindowedFullscreen(bool windowed) {
    if (windowed == m_windowedFullscreen) {
      reassertRoleState();
      return;
    }
    kLog.debug(
        "set_windowed_fullscreen '{}' [{}] -> {}", appId() != nullptr ? appId() : "?", static_cast<const void*>(this),
        windowed
    );
    m_deferredUnfullscreen.clear();
    m_windowedFullscreen = windowed;
    sendClientFullscreen(windowed);
    if (m_xsurface != nullptr && !m_server->xwayland()->frameExtents(m_xsurface).empty()) {
      handleXwaylandFrameExtentsChanged();
    }
    m_windowedFullscreenExitSerial.reset();
    if (!windowed && m_toplevel != nullptr) {
      m_windowedFullscreenExitSerial = m_toplevel->base->scheduled_serial;
    }
  }

  void View::applyDeferredUnfullscreen() {
    if (!m_deferredUnfullscreen.takeOnActivation() || !roleInitialized()) {
      return;
    }
    if (scheduledFullscreen() || currentFullscreen()) {
      kLog.debug("deferred unfullscreen applied on activation for '{}'", appId() != nullptr ? appId() : "?");
      setFullscreen(false);
    }
  }

  void View::toggleFloating(bool focus) {
    if (!m_mapped || !roleInitialized()) {
      return;
    }
    const bool wasTiled = m_tiled;
    const bool keepMaximized = scheduledMaximized() && !scheduledFullscreen() && !currentFullscreen();
    const bool keepMaximizedToEdges = keepMaximized && m_maximizedToEdges;
    const std::optional<wlr_box> floatingRestore = keepMaximized && !wasTiled ? m_maximizeRestoreBox : std::nullopt;
    if (floatingRestore
        && !m_savedScrollingExtent
        && m_workspace != nullptr
        && m_workspace->scrollingLayout() != nullptr
        && !m_workspace->layoutConfig().scrolling.defaultExtentFraction) {
      // A window first opened floating has no earlier column extent. Seed its new column from the normal floating
      // size rather than the maximized client buffer; explicit layout defaults still choose their own extent. A
      // client-chosen width is one tile (same boundary as Workspace::layoutAttach) and never creates a wide column.
      const int primary = m_workspace->scrollingVertical() ? floatingRestore->height : floatingRestore->width;
      m_savedScrollingExtent.px = std::min(primary, m_workspace->scrollViewportExtent());
    }
    if (keepMaximized && wasTiled) {
      // Recover the ordinary column geometry before detaching. A first-time float restores that size; a window
      // that has floated before keeps its remembered floating size and position.
      if (keepMaximizedToEdges) {
        setMaximizedToEdges(false, false);
      }
      setMaximized(false, false);
      if (!m_floating.size() && m_workspace != nullptr) {
        m_workspace->flushArrange();
        const wlr_box normal = m_workspace->layout().targetBox(this);
        if (normal.width > 0 && normal.height > 0) {
          const SizeHints hints = sizeHints();
          m_floating.rememberSize(clampWidth(normal.width, hints), clampHeight(normal.height, hints));
        }
      }
    }
    setFloating(wasTiled, focus);
    if (wasTiled == m_tiled) {
      return;
    }
    if (keepMaximized) {
      if (m_tiled) {
        // Retiling restores the ordinary column extent. Maximize that column again so only the maximize binding
        // consumes its restore extent. Keep the maximized float's geometry out of its normal floating memory.
        if (floatingRestore) {
          m_floating.rememberSize(floatingRestore->width, floatingRestore->height);
          m_floating.rememberPositionFraction({.x = floatingRestore->x, .y = floatingRestore->y}, floatingUsableArea());
        }
        m_maximizeRestoreBox.reset();
      } else {
        // The client can still be committing its maximized tile. Record the floating target explicitly so maximize
        // captures the restore size before the client acknowledges the ordinary-size configure.
        const auto restore = scheduledSize();
        requestFloatingSize(restore.width, restore.height);
      }
      if (keepMaximizedToEdges) {
        setMaximizedToEdges(true);
      } else {
        setMaximized(true);
      }
    }
  }

  void View::restorePinnedSceneParent() {
    if (!m_pinned) {
      return;
    }
    DesktopOutput* output = currentOutput();
    m_server->sceneRoots().liftPinnedAboveFullscreen();
    setSceneParent(output != nullptr ? output->pinnedRoot() : m_server->sceneRoots().tree(SceneRoot::Pinned));
    setNodeEnabled(true);
    raiseToTop();
  }

  void View::applyPinnedState() {
    m_pinned = true;
    m_server->stateEvents().changed(StateEvent::Windows);
    restorePinnedSceneParent();
    if (m_workspace != nullptr) {
      m_workspace->syncViewPresentation(this);
      if (m_workspace->group() != nullptr && m_workspace->group()->output() != nullptr) {
        wlr_output_schedule_frame(m_workspace->group()->output()->wlr());
      }
    }
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onViewPinnedChanged(this);
    }
  }

  void View::togglePinned() { setPinned(!m_pinned, true); }

  void View::setPinned(bool pinned, bool focus) {
    assert(!attached());
    if (!m_mapped
        || !roleInitialized()
        || (pinned && (scheduledFullscreen() || currentFullscreen()))
        || pinned == m_pinned) {
      return;
    }
    resetResizePhysics();
    if (pinned) {
      m_restoreTiledAfterUnpin = m_tiled;
      if (m_tiled) {
        setFloating(true, false);
      }
      applyPinnedState();
      // Pinning a window on a hidden workspace hands it to the output's active workspace.
      if (m_workspace != nullptr && !m_workspace->active() && m_workspace->group() != nullptr) {
        if (Workspace* active = m_workspace->group()->active(); active != nullptr && active->active()) {
          setWorkspace(active);
        }
      }
      if (focus) {
        m_server->focus().focusView(this);
      }
      refreshStateRuleEffects();
      // A float pins without touching the layout, so the occupancy questions need a pass of their own.
      placementFactsChanged();
      return;
    }

    const bool restoreTiled = m_restoreTiledAfterUnpin;
    m_restoreTiledAfterUnpin = false;
    m_pinned = false;
    m_server->stateEvents().changed(StateEvent::Windows);
    if (restoreTiled) {
      setFloating(false, focus);
      if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
        overview->onViewPinnedChanged(this);
      }
      return;
    }
    if (m_workspace != nullptr) {
      setSceneParent(m_workspace->viewLayer(false));
      setOnActiveWorkspace(m_workspace->active());
      m_workspace->syncFloatingStack(this);
      m_workspace->syncViewPresentation(this);
    }
    setNodeEnabled(m_onActiveWorkspace);
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onViewPinnedChanged(this);
    }
    refreshStateRuleEffects();
    placementFactsChanged();
  }

  void View::floatForStackingLayout() {
    if (m_tiled) {
      const bool fullscreen = scheduledFullscreen() || currentFullscreen();
      const auto restore = m_fullscreenRestoreBox;
      toggleFloating(false);
      if (fullscreen) {
        setFullscreen(true);
        // The internal tiled fullscreen exit discards this box. The layout transition must preserve the floating
        // episode that started before fullscreen, rather than capture the fullscreen client buffer on re-entry.
        if (restore) {
          m_fullscreenRestoreBox = restore;
        }
      }
    }
    m_floatedByStackingLayout = true;
  }

  void View::adoptStackingLayoutFloat() {
    m_tiled = false;
    m_tiledSizeRequest.reset();
    m_floatedByStackingLayout = true;
    const bool fullscreen = scheduledFullscreen() || currentFullscreen();
    setSceneParent(fullscreen ? m_workspace->fullscreenTree() : m_workspace->viewLayer(false));
    m_workspace->syncFloatingStack(this);
  }

  void View::setFloating(bool floating, bool focus, TilePlacement placement) {
    if (!floating
        && placement == TilePlacement::Layout
        && m_workspace != nullptr
        && m_workspace->layoutMode() == LayoutMode::Stacking) {
      m_floatedByStackingLayout = true;
      return;
    }
    assert(!attached());
    if (!m_mapped || !roleInitialized()) {
      return;
    }
    kLog.debug(
        "set_floating '{}' [{}] -> {} (tiled={}, pinned={}, fs={})", appId() != nullptr ? appId() : "?",
        static_cast<const void*>(this), floating, m_tiled, m_pinned, scheduledFullscreen()
    );
    // A no-op request must stay a no-op: a redundant "make tiled" call must not unfullscreen or cancel the size
    // animation.
    const bool wantTiled = !floating;
    if (m_tiled == wantTiled) {
      return;
    }
    // A window shows before it joins the layout, which cannot hold a hidden tile.
    if (!floating && m_minimized) {
      setMinimized(false);
    }
    m_floatedByStackingLayout = false;
    if (!floating) {
      clearRegionState();
    }
    if (m_maximizedToEdges) {
      setMaximizedToEdges(false, false);
    }
    m_floatingMaximized = false;
    const bool unpinning = !floating && m_pinned;
    if (unpinning) {
      m_pinned = false;
      m_restoreTiledAfterUnpin = false;
      m_restorePinnedAfterFullscreen = false;
      if (m_workspace != nullptr) {
        setSceneParent(m_workspace->viewLayer(false));
        setOnActiveWorkspace(m_workspace->active());
      }
    }
    cancelSizeAnimation();
    const bool fullscreen = scheduledFullscreen() || currentFullscreen();
    // Only the float direction leaves fullscreen (it owns its own scene tree). Re-tiling a fullscreen view keeps the
    // state and re-inserts it as a fullscreen column, so the client never sees a transient column-sized configure.
    if (floating && fullscreen) {
      setFullscreen(false, FullscreenExitLayout::DeferToCaller);
      // Remember to restore on the next re-tile. Set after setFullscreen,
      // which clears the flag on every leave-fullscreen path.
      m_refullscreenOnTile = true;
    }
    // Consume the memory: a client that itself left fullscreen while floating cleared it (setFullscreen(false) below
    // via its request), so this only fires for a float episode the client still considers fullscreen.
    const bool refullscreen = !floating && !fullscreen && m_refullscreenOnTile;
    m_refullscreenOnTile = floating && m_refullscreenOnTile;
    const bool remaximize = !floating && std::exchange(m_remaximizeOnTile, false);

    if (floating) {
      auto [keepWidth, keepHeight] = floatingRestoreSize();
      // Where the layout puts the tile, read before it leaves the layout. The drawn node lags behind a pending arrange
      // (after a move to another output it is still on the old one), so placing from it would depend on frame timing.
      wlr_box slot{.x = layoutTargetX(), .y = layoutTargetY(), .width = 0, .height = 0};
      if (m_workspace != nullptr) {
        const Workspace::ReleasedTile released = m_workspace->releaseTile(*this);
        if (released.slot) {
          slot = *released.slot;
        }
        if (released.extent) {
          m_savedScrollingExtent = {.px = std::nullopt, .fraction = released.extent};
          m_remaximizeOnTile = released.remaximize;
        }
      }
      const int keepX = slot.x;
      const int keepY = slot.y;
      m_tiled = false;
      m_tiledSizeRequest.reset();
      m_presentedTiledBox = {};
      if (m_workspace != nullptr) {
        setSceneParent(m_workspace->viewLayer(m_tiled));
        m_workspace->syncFloatingStack(this);
      }
      const wlr_box usable = floatingUsableArea();
      const SizeHints hints = sizeHints();
      // The restored size leaves room in the usable area for the title bar and borders. A tab gets its title bar only
      // once it floats, so its tile height can leave no room for it.
      const int border = m_decoration.totalBorderWidth();
      if (usable.width > 0) {
        keepWidth = std::min(keepWidth, clampWidth(usable.width - 2 * border, hints));
      }
      if (usable.height > 0) {
        keepHeight = std::min(keepHeight, clampHeight(usable.height - 2 * border - titleBarHeight(), hints));
      }
      if (m_pendingFloating.widthPx) {
        keepWidth = clampWidth(*m_pendingFloating.widthPx, hints);
        m_pendingFloating.widthPx.reset();
        m_pendingFloating.width.reset();
      } else if (m_pendingFloating.width && usable.width > 0) {
        keepWidth = clampWidth(floatingFractionSize(*m_pendingFloating.width, usable.width, 2 * border), hints);
        m_pendingFloating.width.reset();
      }
      if (m_pendingFloating.heightPx) {
        keepHeight = clampHeight(*m_pendingFloating.heightPx, hints);
        m_pendingFloating.heightPx.reset();
        m_pendingFloating.height.reset();
      } else if (m_pendingFloating.height && usable.height > 0) {
        keepHeight = clampHeight(
            floatingFractionSize(*m_pendingFloating.height, usable.height, 2 * border + titleBarHeight()), hints
        );
        m_pendingFloating.height.reset();
      }
      // Do not clear xdg tiled edges: GTK/Qt often resize (CSD / preferred size) when
      // tiled state is dropped. Floating is a compositor layout concern.
      if (keepWidth > 0
          && keepHeight > 0
          && (scheduledSize().width != keepWidth || scheduledSize().height != keepHeight)) {
        requestFloatingSize(keepWidth, keepHeight);
      }
      beginResizeAnimation(keepWidth, keepHeight);
      int floatX = keepX + 50;
      int floatY = keepY + 50;
      bool usedPendingPosition = false;
      if (m_pendingFloating.position) {
        if (const auto positioned =
                getFloatingPosition(usable, m_pendingFloating.position, std::array{keepWidth, keepHeight})) {
          floatX = positioned->x;
          floatY = positioned->y;
          m_pendingFloating.position.reset();
          usedPendingPosition = true;
        }
      }
      if (!usedPendingPosition) {
        if (const auto restored = m_floating.restoredOrigin(usable)) {
          floatX = restored->x;
          floatY = restored->y;
        }
      }
      if (usable.width > 0 && usable.height > 0 && keepWidth > 0 && keepHeight > 0) {
        const int decoration = m_decoration.totalBorderWidth();
        const int minX = usable.x + decoration;
        const int minY = usable.y + decoration;
        const int maxX = usable.x + usable.width - decoration - keepWidth;
        const int maxY = usable.y + usable.height - decoration - keepHeight;
        floatX = std::clamp(floatX, minX, std::max(minX, maxX));
        floatY = std::clamp(floatY, minY, std::max(minY, maxY));
        m_floating.rememberPositionFraction({.x = floatX, .y = floatY}, usable);
      }
      animateTo(floatX, floatY);
      syncFloatingSurfaceClip();
      // Keep the focus ring when floating a tiled window.
      showDecorations(true);
      if (focus) {
        m_server->focus().focusView(this);
      }
      updateForeignState();
      if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
        overview->onViewFloatingChanged(this);
      }
      refreshStateRuleEffects();
      return;
    }

    const wlr_box usable = floatingUsableArea();
    const wlr_box& geo = geometryBox();
    // A fullscreen geometry is not a floating size; remembering it would make
    // the next float episode restore output-sized dimensions.
    if (!fullscreen && geo.width > 0 && geo.height > 0) {
      m_floating.rememberSize(geo.width, geo.height);
    }
    m_floating.rememberPositionFraction({.x = layoutTargetX(), .y = layoutTargetY()}, usable);

    clearFloatingSizeRequest();
    m_tiled = true;
    m_restorePinnedAfterFullscreen = false;
    // Restore the fullscreen the float toggle dropped BEFORE the layout attach: arrange then sizes the column to the
    // full output instead of a regular column width, and the client sees no transient windowed configure. setFullscreen
    // also reparents and disables borders.
    if (refullscreen) {
      setFullscreen(true);
    }
    const bool wantFullscreen = fullscreen || refullscreen;
    if (m_workspace != nullptr) {
      setSceneParent(homeTree());
      m_workspace->syncFloatingStack(this);
    }
    setTiledState(WLR_EDGE_TOP | WLR_EDGE_RIGHT | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT);
    setMaximizedState(false);
    m_decoration.ensureBorders(m_contentTree);
    m_decoration.setBordersEnabled(!wantFullscreen);
    updateBorderGeometry();
    if (m_workspace != nullptr && placement == TilePlacement::Layout) {
      m_workspace->layoutAttach(this);
    }
    applyCornerRadius();
    updateShadow();
    if (focus) {
      m_server->focus().focusView(this);
    }
    // setFullscreen(true) is not re-run on this path, so its scroll snap does not happen; without it the strip can rest
    // showing the neighbor column beside a viewport-wide fullscreen column.
    if (wantFullscreen && m_workspace != nullptr && placement == TilePlacement::Layout) {
      m_workspace->presentTileChange(*this, Workspace::ArrangeTiming::NextFrame, false);
    }
    // Restore a saved extent only when this view owns the column it created. Joining a named column preserves that
    // column's established extent.
    if (!wantFullscreen
        && m_workspace != nullptr
        && m_workspace->restoreTileExtent(
            *this, m_savedScrollingExtent.px, m_savedScrollingExtent.fraction,
            !m_namedScrollingColumnName || m_ownsNamedScrollingColumnExtent
        )) {
      m_savedScrollingExtent = {};
    }
    if (remaximize && !wantFullscreen && placement == TilePlacement::Layout) {
      setMaximized(true);
    }
    updateForeignState();
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      if (unpinning) {
        overview->onViewPinnedChanged(this);
      } else {
        overview->onViewFloatingChanged(this);
      }
    }
    refreshStateRuleEffects();
  }

  void View::setFullscreen(bool fullscreen, FullscreenExitLayout exitLayout, bool reveal) {
    assert(!attached());
    if (fullscreen || scheduledFullscreen() || currentFullscreen()) {
      resetResizePhysics();
    }
    m_deferredUnfullscreen.clear();
    const bool refreshHoverFocus = !fullscreen
        && m_mapped
        && m_onActiveWorkspace
        && (scheduledFullscreen() || currentFullscreen())
        && config().input.focus.followsMouseEnabled();
    kLog.debug(
        "set_fullscreen '{}' [{}] -> {} (tiled={}, ws_active={})", appId() != nullptr ? appId() : "?",
        static_cast<const void*>(this), fullscreen, m_tiled, m_workspace != nullptr && m_workspace->active()
    );
    if (fullscreen && m_maximizedToEdges) {
      // Fullscreen takes over the same fill without revealing the intermediate tile.
      setMaximizedToEdges(false, /*animate=*/false, /*reveal=*/false);
      m_restoreMaximizedToEdges = true;
    } else if (fullscreen && reveal && m_tiled && m_workspace != nullptr) {
      m_workspace->rememberStripRest(*this);
    }
    if (fullscreen && !m_tiled && !scheduledFullscreen() && !currentFullscreen()) {
      // A requested resize or move may still be awaiting its client buffer or animation. Restore its target geometry.
      const auto [width, height] = floatingSize();
      m_fullscreenRestoreBox.reset();
      if (width > 0 && height > 0) {
        m_fullscreenRestoreBox = {
            .x = layoutTargetX(),
            .y = layoutTargetY(),
            .width = width,
            .height = height,
        };
      }
    }
    const std::optional<wlr_box> floatingRestore = !fullscreen && !m_tiled ? m_fullscreenRestoreBox : std::nullopt;
    // Any leave-fullscreen invalidates a pending float-toggle restore: the
    // float path re-sets the flag right after its own setFullscreen(false).
    if (!fullscreen) {
      m_xCompositorFullscreen = false;
      m_refullscreenOnTile = false;
    }
    const bool unpinning = fullscreen && m_pinned;
    if (fullscreen) {
      if (unpinning) {
        m_pinned = false;
        m_restorePinnedAfterFullscreen = true;
        if (m_workspace != nullptr) {
          setSceneParent(m_workspace->viewLayer(false));
          setOnActiveWorkspace(m_workspace->active());
        }
      }
      clearFloatingSizeRequest();
    }
    // Entering fullscreen during a size animation grows from the size on screen, not from the committed one.
    const bool continuePresentation = fullscreen && sizeAnimating();
    const int presentedWidth = m_presentation.width();
    const int presentedHeight = m_presentation.height();
    cancelSizeAnimation();
    m_tiledSizeRequest.reset();
    if (continuePresentation) {
      m_presentation.setSize(presentedWidth, presentedHeight);
    }
    setFullscreenState(fullscreen);
    if (m_workspace != nullptr) {
      m_workspace->syncFloatingStack(this);
    }
    setFadeAlpha(m_fadeAlpha);
    updateFullscreenPresentation(0, 0);
    if (fullscreen) {
      // scheduled.fullscreen is set; reparent to fullscreen layer.
      setSceneParent(homeTree());
      raiseToTop();
      // Snap scroll to the now viewport-wide column and reflow neighbors.
      if (m_workspace != nullptr) {
        // Arrange now, not at the next frame: the fullscreen configure must carry the output size, and the resize
        // animation must own the presentation before a fast client commits, or that commit shows its old buffer
        // centered on the backdrop. arrange() sends the full-output size even when this workspace is hidden.
        m_workspace->presentTileChange(*this, Workspace::ArrangeTiming::Now, true, reveal);
      }
      if (!m_tiled || m_workspace == nullptr) {
        // Floating fullscreen is not part of the layout; size it directly.
        applyFullscreenLayout(true);
      }
    } else {
      setSceneParent(homeTree());
      if (!m_tiled && m_workspace != nullptr) {
        m_workspace->restackFloatingViews();
      } else {
        raiseToTop();
      }
      if (floatingRestore) {
        requestFloatingSize(floatingRestore->width, floatingRestore->height);
        beginResizeAnimation(floatingRestore->width, floatingRestore->height, true);
        animateTo(floatingRestore->x, floatingRestore->y);
      } else if (m_tiled) {
        m_fullscreenRestoreBox.reset();
      }
    }
    m_decoration.setBordersEnabled(!fullscreen);
    applyCornerRadius();
    updateBlur();
    updateShadow();
    if (!fullscreen && m_restoreMaximizedToEdges) {
      // A compound transition owns its final state. Maximize-to-edges applies that state in its caller, while floating
      // must not carry a stale maximized state after detaching from the layout.
      if (exitLayout == FullscreenExitLayout::Immediate) {
        setMaximizedToEdges(true);
      }
      m_restoreMaximizedToEdges = false;
    }
    const bool restoreTile = !fullscreen && m_tiled && m_workspace != nullptr;
    if (!fullscreen && !restoreTile && !floatingRestore) {
      placeInUsableArea();
    }
    if (!fullscreen && m_restorePinnedAfterFullscreen) {
      m_restorePinnedAfterFullscreen = false;
      applyPinnedState();
    }
    // The returning title bar changes the extent of a vertical tile (see layout/maximize_vertical_title_bar).
    // The arrange below starts its motion from the box on screen (see animation/maximize_to_edges).
    refreshStateRuleEffects(/*present=*/!restoreTile);
    if (restoreTile) {
      if (exitLayout == FullscreenExitLayout::DeferToCaller) {
        // A compound transition, such as floating or maximize-to-edges, sets its final geometry after this returns.
        m_workspace->markArrange(true);
      } else if (!m_maximizedToEdges) {
        // Replace the size in the pending fullscreen configure before wlroots sends it.
        m_workspace->presentTileChange(*this, Workspace::ArrangeTiming::Now, true);
      }
    }
    updateForeignState();
    if (m_workspace != nullptr && m_workspace->group() != nullptr) {
      DesktopOutput* output = m_workspace->group()->output();
      output->presentationChanged();
    }
    if (unpinning) {
      if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
        overview->onViewPinnedChanged(this);
      }
    }
    if (fullscreen && m_mapped && m_onActiveWorkspace) {
      LayerSurface* layer = LayerSurface::fromSurface(m_server->seatFocus().surface());
      if (layer != nullptr && layer->output() == currentOutput() && !layer->acceptsKeyboard()) {
        m_server->focus().focusView(this);
      }
    }
    if (refreshHoverFocus) {
      // A client-side fullscreen exit, such as leaving a browser video, bypasses the compositor action that normally
      // invalidates hover focus. The restored scene may put another tile beneath a stationary pointer, so its next
      // eligible motion must re-run focus selection even without crossing a border.
      m_server->cursor()->invalidateHoverFocus();
      m_server->cursor()->refocusAfterSceneChange();
    }
  }
} // namespace umbriel
