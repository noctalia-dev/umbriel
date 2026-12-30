#include "view/maximize_state.h"

#include "config/config.h"
#include "core/log.h"
#include "view/foreign_toplevel.h"
#include "view/maximize.h"
#include "view/view.h"
#include "view/view_services.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <optional>

namespace umbriel {

  namespace {
    constexpr Logger kLog("view");
  } // namespace

  MaximizeState::MaximizeState(View& view, const ViewServices& services)
      : m_view(view), m_loop(services.protocols.loop) {}

  MaximizeState::~MaximizeState() { cancelAcceptIdle(); }

  void MaximizeState::setState(bool maximized, bool present) {
    m_view.role().setMaximized(maximized);
    m_view.chrome().syncSsdFrame();
    m_view.ruleEffects().refreshState(present);
  }

  void MaximizeState::windowMapped() {
    m_acceptRequests = config().general.honorRestoredMaximize;
    // Firefox often re-assert session maximize after map. With honor off, consume that one request so
    // it cannot override alone/default opening policy; later maximize requests stay valid.
    if (config().general.honorRestoredMaximize) {
      m_consumeRestored = false;
    } else if (m_view.role().requestedMaximized()) {
      m_consumeRestored = true;
    }
    m_acceptIdle = wl_event_loop_add_idle(m_loop, onAcceptRequests, this);
    if (m_acceptIdle == nullptr) {
      kLog.error("failed to register opening maximize idle source");
      m_acceptRequests = true;
    }
  }

  void MaximizeState::windowUnmapped() {
    reset();
    m_acceptRequests = false;
    m_consumeRestored = false;
    m_acceptSerial.reset();
    cancelAcceptIdle();
  }

  void MaximizeState::commitApplied() {
    if (m_acceptSerial && m_view.role().configureSettled(*m_acceptSerial)) {
      m_acceptSerial.reset();
      m_acceptRequests = true;
    }
    // The first root commit after the opening gate settles the restore sequence.
    // A later maximize request is client intent and must not be consumed.
    if (m_acceptRequests) {
      m_consumeRestored = false;
    }
  }

  void MaximizeState::cancelAcceptIdle() {
    if (m_acceptIdle != nullptr) {
      wl_event_source_remove(m_acceptIdle);
      m_acceptIdle = nullptr;
    }
  }

  void MaximizeState::reset() {
    m_floatingMaximized = false;
    m_remaximizeOnTile = false;
    m_toEdges = false;
    m_restoreToEdges = false;
  }

  void MaximizeState::resumeToEdges(bool apply) {
    if (m_restoreToEdges && apply) {
      setToEdges(true);
    }
    m_restoreToEdges = false;
  }

  void MaximizeState::onAcceptRequests(void* data) {
    auto* self = static_cast<MaximizeState*>(data);
    self->m_acceptIdle = nullptr;
    if (!self->m_view.mapped() || self->m_acceptRequests) {
      return;
    }
    // Clients such as kitty restore maximize just after their first frame. Keep the gate closed until the client
    // acknowledges the configure that carries the opening layout.
    self->m_acceptSerial = self->m_view.role().outstandingSerial();
    self->m_acceptRequests = !self->m_acceptSerial.has_value();
  }

  void MaximizeState::set(bool maximized, bool animate) {
    if (m_view.placement().tiled() && m_view.ownWorkspace() != nullptr) {
      m_floatingMaximized = false;
      if (m_toEdges) {
        setToEdges(false);
      }
      m_view.ownWorkspace()->setColumnFullWidth(m_view, maximized, animate);
      m_view.foreign().syncState();
      return;
    }

    if (maximized || m_floatingMaximized || m_view.role().scheduledMaximized()) {
      m_view.drag().resetResizePhysics();
    }
    // Record the target before cancelSizeAnimation synchronizes the current presentation back through the workspace.
    m_floatingMaximized = maximized;
    m_remaximizeOnTile = maximized;
    const bool animateFloating = animate && m_view.ownWorkspace() != nullptr;
    if (!animateFloating) {
      m_view.presentation().cancelSizeAnimation();
    }
    const bool wasMaximized = m_view.role().scheduledMaximized();
    if (maximized && !wasMaximized) {
      // Capture where the float is heading, not where it currently sits.
      // Dropping fullscreen queues a configure and starts a move, so
      // base->geometry still holds the fullscreen size and the scene node is
      // mid-flight from the fullscreen origin. Restoring from either would
      // strand the float at output size with no way back.
      const auto [restoreWidth, restoreHeight] = m_view.floatingSize().current();
      m_view.floatingSize().clearRequest();
      m_view.floatingGeometry().setMaximizeRestoreBox(std::nullopt);
      if (restoreWidth > 0 && restoreHeight > 0) {
        m_view.floatingGeometry().setMaximizeRestoreBox(
            wlr_box{
                .x = m_view.motion().targetX(),
                .y = m_view.motion().targetY(),
                .width = restoreWidth,
                .height = restoreHeight,
            }
        );
      }

      m_view.floatingGeometry().placeMaximized(
          m_view.floatingGeometry().maximizedBox(m_view.floatingGeometry().usableArea()), animateFloating
      );
    } else if (!maximized && wasMaximized && m_view.floatingGeometry().maximizeRestoreBox()) {
      const wlr_box restore = *m_view.floatingGeometry().maximizeRestoreBox();
      m_view.floatingSize().request(restore.width, restore.height);
      if (animateFloating) {
        m_view.presentation().beginResizeAnimation(restore.width, restore.height);
        m_view.motion().animateTo(restore.x, restore.y);
      } else {
        m_view.motion().setPosition(restore.x, restore.y);
      }
      m_view.floatingGeometry().setMaximizeRestoreBox(std::nullopt);
    } else if (maximized) {
      // Maximize and maximize-to-edges fill different boxes, so a float switching between them is refit.
      m_view.floatingGeometry().placeMaximized(
          m_view.floatingGeometry().maximizedBox(m_view.floatingGeometry().usableArea()), false
      );
    }
    setState(maximized);
    if (!m_view.presentation().sizeAnimating()) {
      m_view.floatingSize().syncSurfaceClip();
    }
    m_view.foreign().syncState();
  }

  bool MaximizeState::setForDrop(std::optional<FloatingPoint> restoreOrigin, bool toEdges) {
    if (!m_view.region().available()) {
      return false;
    }
    // A region placement and a maximization are different placements; the drop picks one.
    m_view.region().forget();
    const bool wasMaximized = m_view.role().scheduledMaximized();
    if (wasMaximized && m_toEdges == toEdges) {
      // Already maximized in the requested mode: the drop leaves it that way.
      return true;
    }
    if (toEdges) {
      setToEdges(true, true);
    } else {
      if (m_toEdges) {
        setToEdges(false, false);
      }
      set(true, true);
    }
    if (std::optional<wlr_box> restore = m_view.floatingGeometry().maximizeRestoreBox();
        !wasMaximized && restoreOrigin && restore) {
      // The normal box is the one the window had before the drag, not where the pointer released it.
      restore->x = restoreOrigin->x;
      restore->y = restoreOrigin->y;
      m_view.floatingGeometry().setMaximizeRestoreBox(restore);
    }
    return true;
  }

  void MaximizeState::handleRequest() {
    if (!m_view.role().initialized()) {
      return;
    }
    // An attached dialog's size is its own, but its placement is its parent's.
    if (m_view.attachment().attached()) {
      m_view.role().reassert();
      return;
    }
    if (!m_view.mapped()) {
      if (config().general.honorRestoredMaximize && m_view.role().requestedMaximized()) {
        // Some clients restore maximization only after acknowledging the first
        // configure. Reconfigure before they map a buffer so their first visible
        // content already matches the maximized layout target.
        m_view.handleCommit(true);
      } else if (m_view.role().requestedMaximized()) {
        m_consumeRestored = true;
      }
      return;
    }
    if (!m_acceptRequests) {
      // A mapped request before the opening gate is itself the restore re-assert.
      // Consume it here so no later request inherits the suppression.
      if (!config().general.honorRestoredMaximize && m_view.role().requestedMaximized()) {
        m_consumeRestored = false;
      }
      return;
    }
    // Alone-owned maximize is compositor policy. Clients that closed unmaximized (Firefox) re-assert that after map
    // and would otherwise undo the is_alone default_maximize flash.
    if (m_view.alone().ownsMaximize()) {
      m_consumeRestored = false;
      if (m_view.role().requestedMaximized() != m_view.role().scheduledMaximized()) {
        setState(m_view.role().scheduledMaximized());
      }
      return;
    }
    if (m_consumeRestored && m_view.role().requestedMaximized()) {
      // Drop the opening restore re-assert without granting the client maximize ownership. If the compositor (alone
      // rule, etc.) already maximized, stay there; otherwise re-ack the unmaximized configure.
      m_consumeRestored = false;
      if (!m_view.role().scheduledMaximized()) {
        setState(false);
      }
      return;
    }
    m_consumeRestored = false;
    setLikeClientRequest(m_view.role().requestedMaximized());
  }

  void MaximizeState::setToEdges(bool maximized, bool animate, bool reveal) {
    if (!maximized) {
      m_restoreToEdges = false;
    }
    if (!m_view.role().initialized() || maximized == m_toEdges) {
      return;
    }
    const bool maximizingTile = maximized && m_view.placement().tiled() && m_view.ownWorkspace() != nullptr;
    if (maximizingTile && !m_view.ownWorkspace()->cover().allows(m_view)) {
      // In Dwindle and Master it would cover the other tiles, and a tile never covers the focused one.
      setState(false);
      return;
    }
    // Resuming after fullscreen continues the same fill, even for an opener without a saved position
    // (see focus/unfocused_opening_reveal).
    if (maximizingTile && reveal && !m_restoreToEdges) {
      m_view.ownWorkspace()->rememberStripRest(m_view);
    }
    m_view.drag().resetResizePhysics();
    const bool leavingFullscreen = maximized && m_view.role().scheduledFullscreen();
    if (leavingFullscreen) {
      m_view.fullscreen().set(false, FullscreenExitLayout::DeferToCaller);
    }
    if (m_view.placement().tiled() || !animate) {
      m_view.presentation().cancelSizeAnimation();
    }

    m_toEdges = maximized;
    const bool arrangeOnEntry = maximizingTile && animate && !leavingFullscreen;
    if (arrangeOnEntry) {
      // Take over the presentation before the state change can show the new width (see animation/maximize_to_edges).
      m_view.ownWorkspace()->presentTileChange(m_view, Workspace::ArrangeTiming::Now, true, reveal);
    }
    bool columnFullWidth = false;
    if (!maximized
        && m_view.placement().tiled()
        && m_view.ownWorkspace() != nullptr
        && !m_view.role().scheduledFullscreen()) {
      const int column = m_view.ownWorkspace()->layout().columnOf(&m_view);
      columnFullWidth = column >= 0 && m_view.ownWorkspace()->layout().isFullWidth(column);
    }
    // A deferred fullscreen exit needs its final size in the pending configure.
    const bool arrangeNow = !arrangeOnEntry && ((animate && m_view.placement().tiled()) || leavingFullscreen);
    if (m_view.placement().tiled()) {
      // The arrange below starts its motion from the box on screen (see animation/maximize_to_edges).
      setState(maximized || columnFullWidth, /*present=*/!arrangeNow);
    } else {
      set(maximized, animate);
    }
    m_view.chrome().showBorders(!maximized && !m_view.role().scheduledFullscreen());
    if (m_view.ownWorkspace() != nullptr && !arrangeOnEntry) {
      // Restore after the title bar rules apply (see layout/maximize_vertical_title_bar).
      const auto timing = arrangeNow ? Workspace::ArrangeTiming::Now : Workspace::ArrangeTiming::NextFrame;
      m_view.ownWorkspace()->presentTileChange(m_view, timing, animate, reveal);
    }
    m_view.foreign().syncState();
    m_view.ruleEffects().refreshState();
  }

  void MaximizeState::toggleToEdges() { setToEdges(!m_toEdges); }

  void MaximizeState::toggle() {
    set(m_view.placement().tiled() ? !m_view.role().scheduledMaximized() : !m_floatingMaximized);
  }

  void MaximizeState::setLikeClientRequest(bool maximized) {
    if (!maximized && m_toEdges) {
      setToEdges(false);
      return;
    }
    // The one implementation of the client-request target policy, shared by
    // handleRequest and the pointer gesture: tiled and stacking windows
    // honor the workspace's client_maximize. Floats above tiled layouts keep the
    // default behavior. The gesture passes the direction explicitly because it
    // computes the opposite of the current state at its second press.
    if (m_view.ownWorkspace() != nullptr
        && (m_view.placement().tiled() || m_view.ownWorkspace()->layoutMode() == LayoutMode::Stacking)
        && maximizeRequestTargetsEdges(
            maximized, m_toEdges, m_view.ownWorkspace()->layoutConfig().clientMaximize == ClientMaximize::Edges
        )) {
      setToEdges(maximized);
      return;
    }
    set(maximized);
  }

  void MaximizeState::restoreForMove() {
    // Fullscreen temporarily covers an underlying floating-maximized state.
    // Moving the fullscreen surface must not consume the state that should be
    // revealed when fullscreen ends.
    if (m_view.role().scheduledFullscreen() || m_view.role().currentFullscreen()) {
      return;
    }
    if (m_toEdges) {
      setToEdges(false, false);
    } else if (m_floatingMaximized) {
      set(false, false);
    }
  }

  void MaximizeState::dropForResize() {
    if (m_view.placement().tiled() || !m_view.role().initialized()) {
      return;
    }
    if (!m_toEdges && !m_floatingMaximized) {
      return;
    }
    // Not set(false)/setToEdges(false): those replay the restore box and would undo the size the
    // caller is about to request.
    m_view.presentation().cancelSizeAnimation();
    const bool wasEdges = m_toEdges;
    reset();
    m_view.floatingGeometry().setMaximizeRestoreBox(std::nullopt);
    setState(false);
    if (wasEdges) {
      m_view.chrome().showBorders(!m_view.role().scheduledFullscreen());
    }
    m_view.foreign().syncState();
    m_view.ruleEffects().refreshState();
  }

} // namespace umbriel
