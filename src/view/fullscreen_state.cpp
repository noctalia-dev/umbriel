#include "view/fullscreen_state.h"

#include "config/config.h"
#include "core/log.h"
#include "core/seat_focus.h"
#include "focus/focus_manager.h"
#include "layer/layer_surface.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "view/foreign_toplevel.h"
#include "view/view.h"
#include "view/view_services.h"
#include "wlr.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <cassert>
#include <optional>

namespace umbriel {

  namespace {
    constexpr Logger kLog("view");
  } // namespace

  FullscreenState::FullscreenState(View& view, const ViewServices& services)
      : m_view(view), m_outputs(services.scene.outputs), m_seat(services.session.seat),
        m_workspaces(services.desktop.workspaces), m_overview(services.desktop.overview), m_focus(services.focus),
        m_pointer(services.pointer) {}

  wlr_box FullscreenState::layoutBox() const {
    if (m_view.ownWorkspace() != nullptr) {
      const wlr_box box = m_view.ownWorkspace()->projection().fullscreenBox(&m_view);
      if (box.width > 0 && box.height > 0) {
        return box;
      }
    }
    return area();
  }

  wlr_box FullscreenState::area() const {
    DesktopOutput* output = nullptr;
    if (m_view.ownWorkspace() != nullptr && m_view.ownWorkspace()->group() != nullptr) {
      output = m_view.ownWorkspace()->group()->output();
    }
    if (output == nullptr) {
      output = m_view.currentOutput();
    }
    wlr_output* wlrOutput = output != nullptr ? output->wlr() : m_outputs.preferredWlr();
    wlr_box fullArea{};
    wlr_output_layout_get_box(m_outputs.layout(), wlrOutput, &fullArea);
    return fullArea;
  }

  void FullscreenState::applyLayout(bool animate) {
    const wlr_box fullArea = area();
    if (fullArea.width <= 0 || fullArea.height <= 0) {
      return;
    }
    if (m_view.role().scheduledSize().width != fullArea.width
        || m_view.role().scheduledSize().height != fullArea.height) {
      m_view.role().configureSize(fullArea.width, fullArea.height);
    }
    if (m_view.fade().fullscreenOpening()) {
      // windows_in owns the node position and the presented size until the fade ends; the layout owns only the box
      // they are derived from.
      m_view.motion().setLayoutTarget(fullArea.x, fullArea.y);
      m_view.presentation().placeBox(fullArea);
    } else if (animate) {
      m_view.presentation().beginResizeAnimation(fullArea.width, fullArea.height, true);
      m_view.motion().animateTo(fullArea.x, fullArea.y);
    } else if (!m_view.motion().posX().animating() && !m_view.motion().posY().animating()) {
      m_view.motion().setPosition(fullArea.x, fullArea.y);
    }

    m_view.presentation().apply(
        {.x = m_view.motion().layoutX(),
         .y = m_view.motion().layoutY(),
         .width = fullArea.width,
         .height = fullArea.height}
    );
  }

  void FullscreenState::setState(bool fullscreen) {
    m_view.role().setFullscreen(fullscreen);
    m_view.chrome().syncSsdFrame();
  }

  void FullscreenState::windowUnmapped() {
    m_restorePinnedAfterFullscreen = false;
    m_compositorOwned = false;
  }

  DesktopOutput* FullscreenState::requestedOutput() const {
    if (m_view.role().toplevel() == nullptr || !m_view.role().toplevel()->requested.fullscreen) {
      return nullptr;
    }
    DesktopOutput* output = DesktopOutput::from(m_view.role().toplevel()->requested.fullscreen_output);
    if (output == nullptr || wlr_output_layout_get(m_outputs.layout(), output->wlr()) == nullptr) {
      return nullptr;
    }
    return output;
  }

  void FullscreenState::handleRequest() {
    if (!m_view.role().initialized()) {
      return;
    }
    kLog.debug(
        "request_fullscreen '{}' [{}]: {}", m_view.role().appId() != nullptr ? m_view.role().appId() : "?",
        static_cast<const void*>(&m_view), m_view.role().requestedFullscreen()
    );

    const bool requested = m_view.role().requestedFullscreen();
    if (m_view.attachment().attached()) {
      m_view.role().reassert();
      return;
    }
    if (m_view.role().windowedFullscreen()) {
      // A video player's own fullscreen button stays in the tile; its exit leaves windowed fullscreen.
      setWindowed(requested);
      return;
    }
    if (!m_view.mapped()) {
      m_view.handleCommit(true);
      return;
    }
    if (requested
        && !m_view.role().scheduledFullscreen()
        && m_view.rules().resolved().windowedFullscreen.value_or(false)) {
      setWindowed(true);
      return;
    }
    if (!requested && m_view.role().scheduledFullscreen() && m_compositorOwned) {
      kLog.debug(
          "request_fullscreen denied for compositor-owned X11 '{}'",
          m_view.role().appId() != nullptr ? m_view.role().appId() : "?"
      );
      m_view.role().reassert();
      return;
    }
    bool movedOutput = false;
    if (DesktopOutput* output = requestedOutput(); output != nullptr && !m_view.inScratchpad()) {
      WorkspaceGroup* group = m_workspaces.groupOn(output);
      Workspace* destination = group != nullptr ? group->active() : nullptr;
      if (destination != nullptr && destination != m_view.ownWorkspace()) {
        const bool activated = m_view.role().scheduledActivated();
        m_view.moveToWorkspace(destination);
        movedOutput = m_view.ownWorkspace() == destination;
        if (movedOutput && activated) {
          m_focus.focusView(&m_view, FocusReason::Directional);
        }
      }
    }
    const FullscreenRequestDisposition disposition = m_deferredExit.observeClientRequest(
        requested, m_view.role().scheduledActivated(), m_view.role().scheduledFullscreen()
    );

    if (disposition == FullscreenRequestDisposition::Acknowledge && !movedOutput) {
      // Wine spams set_fullscreen while already fullscreen. Acknowledge without the visible reparent, scroll snap, and
      // arrange churn that a full set() would run. Observing this newer request also clears any parked
      // unfullscreen, so activation cannot apply stale client intent.
      m_view.role().reassert();
      return;
    }

    if (disposition == FullscreenRequestDisposition::Park) {
      // Wine games commonly unfullscreen when they lose focus. Park that request briefly instead of ripping the game
      // out of the fullscreen strip; xdg or foreign activation consumes it, while expiry preserves fullscreen.
      kLog.debug(
          "request_fullscreen parked for deactivated '{}'",
          m_view.role().appId() != nullptr ? m_view.role().appId() : "?"
      );
      m_view.role().reassert();
      return;
    }

    // Honor the client's requested state (not a blind toggle).
    set(requested);
  }

  void FullscreenState::toggle() {
    if (!m_view.role().initialized()) {
      return;
    }
    const bool fullscreen = !m_view.role().scheduledFullscreen();
    m_compositorOwned = m_view.role().xwayland() != nullptr && fullscreen;
    set(fullscreen);
  }

  void FullscreenState::toggleWindowed() {
    if (!m_view.role().initialized() || m_view.attachment().attached()) {
      return;
    }
    if (!m_view.role().windowedFullscreen() && m_view.role().scheduledFullscreen()) {
      set(false);
    }
    setWindowed(!m_view.role().windowedFullscreen());
  }

  void FullscreenState::setWindowed(bool windowed) {
    if (windowed == m_view.role().windowedFullscreen()) {
      m_view.role().reassert();
      return;
    }
    kLog.debug(
        "set_windowed_fullscreen '{}' [{}] -> {}", m_view.role().appId() != nullptr ? m_view.role().appId() : "?",
        static_cast<const void*>(&m_view), windowed
    );
    m_deferredExit.clear();
    m_view.role().setWindowedFullscreen(windowed);
  }

  void FullscreenState::applyDeferredExit() {
    if (!m_deferredExit.takeOnActivation() || !m_view.role().initialized()) {
      return;
    }
    if (m_view.role().scheduledFullscreen() || m_view.role().currentFullscreen()) {
      kLog.debug(
          "deferred unfullscreen applied on activation for '{}'",
          m_view.role().appId() != nullptr ? m_view.role().appId() : "?"
      );
      set(false);
    }
  }

  void FullscreenState::set(bool fullscreen, FullscreenExitLayout exitLayout, bool reveal) {
    assert(!m_view.attachment().attached());
    if (fullscreen || m_view.role().scheduledFullscreen() || m_view.role().currentFullscreen()) {
      m_view.drag().resetResizePhysics();
    }
    m_deferredExit.clear();
    const bool refreshHoverFocus = !fullscreen
        && m_view.mapped()
        && m_view.ownWorkspaceShown()
        && (m_view.role().scheduledFullscreen() || m_view.role().currentFullscreen())
        && config().input.focus.followsMouseEnabled();
    kLog.debug(
        "set_fullscreen '{}' [{}] -> {} (tiled={}, ws_active={})",
        m_view.role().appId() != nullptr ? m_view.role().appId() : "?", static_cast<const void*>(&m_view), fullscreen,
        m_view.placement().tiled(), m_view.ownWorkspace() != nullptr && m_view.ownWorkspace()->active()
    );
    if (fullscreen && m_view.maximize().toEdges()) {
      // Fullscreen takes over the same fill without revealing the intermediate tile.
      m_view.maximize().setToEdges(false, /*animate=*/false, /*reveal=*/false);
      m_view.maximize().resumeToEdgesLater();
    } else if (fullscreen && reveal && m_view.placement().tiled() && m_view.ownWorkspace() != nullptr) {
      m_view.ownWorkspace()->rememberStripRest(m_view);
    }
    if (fullscreen
        && !m_view.placement().tiled()
        && !m_view.role().scheduledFullscreen()
        && !m_view.role().currentFullscreen()) {
      // A requested resize or move may still be awaiting its client buffer or animation. Restore its target geometry.
      const auto [width, height] = m_view.floatingSize().current();
      m_view.floatingGeometry().setFullscreenRestoreBox(std::nullopt);
      if (width > 0 && height > 0) {
        m_view.floatingGeometry().setFullscreenRestoreBox(
            wlr_box{
                .x = m_view.motion().targetX(),
                .y = m_view.motion().targetY(),
                .width = width,
                .height = height,
            }
        );
      }
    }
    const std::optional<wlr_box> floatingRestore =
        !fullscreen && !m_view.placement().tiled() ? m_view.floatingGeometry().fullscreenRestoreBox() : std::nullopt;
    // Any leave-fullscreen invalidates a pending float-toggle restore: the
    // float path re-sets the flag right after it leaves fullscreen.
    if (!fullscreen) {
      m_compositorOwned = false;
      m_refullscreenOnTile = false;
    }
    const bool unpinning = fullscreen && m_view.placement().ownPinned();
    if (fullscreen) {
      if (unpinning) {
        m_view.placement().suspendPinned();
        m_restorePinnedAfterFullscreen = true;
        if (m_view.ownWorkspace() != nullptr) {
          m_view.stacking().setParent(m_view.ownWorkspace()->viewLayer(false));
          m_view.setOnActiveWorkspace(m_view.ownWorkspace()->active());
        }
      }
      m_view.floatingSize().clearRequest();
    }
    // Entering fullscreen during a size animation grows from the size on screen, not from the committed one.
    const bool continuePresentation = fullscreen && m_view.presentation().sizeAnimating();
    const int presentedWidth = m_view.presentation().size().width();
    const int presentedHeight = m_view.presentation().size().height();
    m_view.presentation().cancelSizeAnimation();
    m_view.presentation().forgetTiledRequest();
    if (continuePresentation) {
      m_view.presentation().size().setSize(presentedWidth, presentedHeight);
    }
    setState(fullscreen);
    if (m_view.ownWorkspace() != nullptr) {
      m_view.ownWorkspace()->floating().sync(&m_view);
    }
    m_view.opacity().reapply();
    m_view.presentation().updateFullscreen(0, 0);
    if (fullscreen) {
      // scheduled.fullscreen is set; reparent to fullscreen layer.
      m_view.stacking().setParent(m_view.stacking().homeTree());
      m_view.stacking().raise();
      // Snap scroll to the now viewport-wide column and reflow neighbors.
      if (m_view.ownWorkspace() != nullptr) {
        // Arrange now, not at the next frame: the fullscreen configure must carry the output size, and the resize
        // animation must own the presentation before a fast client commits, or that commit shows its old buffer
        // centered on the backdrop. arrange() sends the full-output size even when this workspace is hidden.
        m_view.ownWorkspace()->presentTileChange(m_view, Workspace::ArrangeTiming::Now, true, reveal);
      }
      if (!m_view.placement().tiled() || m_view.ownWorkspace() == nullptr) {
        // Floating fullscreen is not part of the layout; size it directly.
        applyLayout(true);
      }
    } else {
      m_view.stacking().setParent(m_view.stacking().homeTree());
      if (!m_view.placement().tiled() && m_view.ownWorkspace() != nullptr) {
        m_view.ownWorkspace()->floating().restack();
      } else {
        m_view.stacking().raise();
      }
      if (floatingRestore) {
        m_view.floatingSize().request(floatingRestore->width, floatingRestore->height);
        m_view.presentation().beginResizeAnimation(floatingRestore->width, floatingRestore->height, true);
        m_view.motion().animateTo(floatingRestore->x, floatingRestore->y);
      } else if (m_view.placement().tiled()) {
        m_view.floatingGeometry().setFullscreenRestoreBox(std::nullopt);
      }
    }
    m_view.chrome().decoration().setBordersEnabled(!fullscreen);
    m_view.chrome().applyCornerRadius();
    m_view.blur().update();
    m_view.chrome().updateShadow();
    if (!fullscreen) {
      // A compound transition owns its final state. Maximize-to-edges applies that state in its caller, while floating
      // must not carry a stale maximized state after detaching from the layout.
      m_view.maximize().resumeToEdges(exitLayout == FullscreenExitLayout::Immediate);
    }
    const bool restoreTile = !fullscreen && m_view.placement().tiled() && m_view.ownWorkspace() != nullptr;
    if (!fullscreen && !restoreTile && !floatingRestore) {
      m_view.floatingGeometry().place();
    }
    if (!fullscreen && m_restorePinnedAfterFullscreen) {
      m_restorePinnedAfterFullscreen = false;
      m_view.placement().applyPinnedState();
    }
    // The returning title bar changes the extent of a vertical tile (see layout/maximize_vertical_title_bar).
    // The arrange below starts its motion from the box on screen (see animation/maximize_to_edges).
    m_view.ruleEffects().refreshState(/*present=*/!restoreTile);
    if (restoreTile) {
      if (exitLayout == FullscreenExitLayout::DeferToCaller) {
        // A compound transition, such as floating or maximize-to-edges, sets its final geometry after this returns.
        m_view.ownWorkspace()->markArrange(true);
      } else if (!m_view.maximize().toEdges()) {
        // Replace the size in the pending fullscreen configure before wlroots sends it.
        m_view.ownWorkspace()->presentTileChange(m_view, Workspace::ArrangeTiming::Now, true);
      }
    }
    m_view.foreign().syncState();
    if (m_view.ownWorkspace() != nullptr && m_view.ownWorkspace()->group() != nullptr) {
      DesktopOutput* output = m_view.ownWorkspace()->group()->output();
      output->presentationChanged();
    }
    if (unpinning) {
      if (Overview& overview = m_overview; overview.active()) {
        overview.onViewPinnedChanged(&m_view);
      }
    }
    if (fullscreen && m_view.mapped() && m_view.ownWorkspaceShown()) {
      LayerSurface* layer = LayerSurface::fromSurface(m_seat.surface());
      if (layer != nullptr && layer->output() == m_view.currentOutput() && !layer->acceptsKeyboard()) {
        m_focus.focusView(&m_view);
      }
    }
    if (refreshHoverFocus) {
      // A client-side fullscreen exit, such as leaving a browser video, bypasses the compositor action that normally
      // invalidates hover focus. The restored scene may put another tile beneath a stationary pointer, so its next
      // eligible motion must re-run focus selection even without crossing a border.
      m_pointer.hoverInvalidated();
      m_pointer.sceneChanged();
    }
  }

} // namespace umbriel
