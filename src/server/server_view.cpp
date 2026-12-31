#include "core/log.h"
#include "input/cursor.h"
#include "input/input_capture.h"
#include "input/pointer_warp_protocol.h"
#include "input/seat.h"
#include "input/toplevel_drag.h"
#include "layer/layer_surface.h"
#include "layer/material/shell_material.h"
#include "lock/session_lock.h"
#include "output/color_manager.h"
#include "output/desktop_frame.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/background_effect.h"
#include "scene/close_snapshots.h"
#include "scene/effect_registry.h"
#include "scene/scene_context.h"
#include "server/actions/navigation.h"
#include "server/actions/targets.h"
#include "server/capture_scale_protocol.h"
#include "server/clipboard_image.h"
#include "server/ipc.h"
#include "server/output_region_capture_protocol.h"
#include "server/permissions.h"
#include "server/renderer_recovery.h"
#include "server/screenshot.h"
#include "server/server.h"
#include "view/popup.h"
#include "view/view.h"
#include "view/window_protocols.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_displacement.h"
#include "workspace/workspace_group.h"
#if UMBRIEL_HAS_XWAYLAND
#include "view/xwayland_role.h"
#include "xwayland/window.h"
#include "xwayland/xwayland.h"
#endif

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>

namespace umbriel {

  OverviewHooks Server::overviewHooks() {
    return {
        .pointer =
            {
                .cursorChanged = [this] { m_cursor->refreshInteractiveCursor(); },
                .dropWheelTravel = [this] { m_cursor->wheel().reset(); },
                .endGrab = [this] { m_cursor->grab().reset(); },
                .releaseWindows =
                    [this] {
                      m_cursor->focus().clear();
                      m_cursor->constraints().clear();
                    },
                .warpTo = [this](View& view) { m_cursor->warpToView(view); },
                .cardDragMoved = [this] { m_cursor->dragEdgeScroll().update(); },
                .cardDragEnded = [this] { m_cursor->handleDataDragEnded(); },
                .hold = m_pointerHold,
            },
        .stripScroll =
            {
                .begin = [this](double lx, double ly) { return m_gestures->beginPointerScroll(lx, ly); },
                .update = [this](
                              double dx, double dy, uint32_t timeMsec
                          ) { m_gestures->updatePointerScroll(dx, dy, timeMsec); },
                .end = [this](bool cancelled, uint32_t timeMsec) { m_gestures->endPointerScroll(cancelled, timeMsec); },
            },
        .takeSwipe = [this] { return m_gestures->pickSwitchForOverview(); },
        .drawnWindowsChanged = [this] { m_clientFrames->scheduleSuspensionSync(); },
        .windowsHidden = [this] { m_clientFrames->arm(); },
        .runAction =
            [this](KeybindAction action) {
              Keybind bind;
              bind.action = action;
              return m_actions->run(bind);
            },
    };
  }

  void Server::createViewServices(const Desktop& desktop) {
#if UMBRIEL_HAS_XWAYLAND
    const auto refreshUnmanaged = [this] {
      if (m_xwayland != nullptr) {
        m_xwayland->refreshCaptureProtection();
      }
    };
#else
    const auto refreshUnmanaged = [] {};
#endif
    m_captureProtection.emplace(m_registry, m_desktopOutputs, m_displacement.ref(), *m_clientFrames, refreshUnmanaged);
    m_viewServices.emplace(
        ViewServices{
            .scene =
                {
                    .outputs = m_desktopOutputs,
                    .roots = *m_sceneRoots,
                    .clock = m_animations,
                    .effects = m_effects,
                    .closeSnapshots = m_closeSnapshots,
                },
            .session = sessionContext(),
            .desktop = desktop,
            .focus = *m_focus,
            .hold = m_pointerHold,
            .hitTest = *m_hitTest,
            .frames = *m_clientFrames,
            .idle = *m_idleInhibitors,
            .captures = *m_captureSessions,
            .captureProtection = *m_captureProtection,
            .displacement = *m_displacement,
            .activation = *m_activation,
            .icons = *m_toplevelIconProtocol,
            .colors = m_surfaceColors,
            .backgroundEffects = *m_backgroundEffect,
            .protocols =
                {
                    .loop = wl_display_get_event_loop(m_display),
                    .contentTypes = m_contentTypeManager,
                    .foreignToplevels = m_foreignToplevelManager,
                    .extForeignToplevels = m_extForeignToplevelList,
                    .securityContext =
                        [this](const wl_client* client) { return m_clientPolicy->securityContext(client); },
                },
            .pointer = {
                .hover =
                    {
                        .sceneChanged = [this] { m_cursor->hover().refocusAfterSceneChange(); },
                        .invalidated = [this] { m_cursor->hover().invalidate(); },
                    },
                .grab =
                    {
                        .moveRequested = [this](
                                             View& view, wlr_seat_client* client, uint32_t serial
                                         ) { m_cursor->grab().beginClientMove(&view, client, serial); },
                        .resizeRequested = [this](
                                               View& view, wlr_seat_client* client, uint32_t serial, uint32_t edges
                                           ) { m_cursor->grab().beginClientResize(&view, client, serial, edges); },
                    },
                .warpTo = [this](View& view) { m_cursor->warpToView(view); },
                .windowUnmapped = [this](const View& view) { m_cursor->forgetView(&view); },
                .cancelGrab = [this] { m_cursor->grab().reset(); },
                .dragCarries =
                    [this](const wlr_xdg_toplevel* toplevel) { return m_seat->toplevelDrags().attached(toplevel); },
                .carriedWindowMapped =
                    [this](View& view, bool tileOnDrop) { m_seat->toplevelDrags().mapped(&view, tileOnDrop); },
                .carriedWindowUnmapped = [this](View& view) { m_seat->toplevelDrags().unmapped(&view); },
            },
            .hooks = {
                .roleDestroyed = [this](View& view) { removeView(&view); },
                .shortcutsInhibitChanged = [this] { m_shortcutsInhibitors->refresh(); },
                .resolveEffect = [this](
                                     EffectSlot& slot, EffectKind kind, bool active
                                 ) { m_effectSelections.resolve(slot, kind, active); },
                .effectsReleased = [this] { m_effects.prepare(m_renderDevice.renderer()); },
            },
        }
    );
  }

  PopupServices Server::popupServices() {
    return {.effects = m_effects, .backgroundEffects = *m_backgroundEffect, .shellMaterial = *m_shellMaterial};
  }

  View& Server::adoptView(std::unique_ptr<View> view) {
    View& adopted = m_registry.add(std::move(view));
    m_activation->assignLaunchOriginFromEnvironment(adopted);
    return adopted;
  }

  void Server::removeView(View* view) {
    if (view == nullptr) {
      return;
    }
    for (const auto& output : m_outputs->all()) {
      output->color().forget(view);
    }
    const bool hadKeyboardFocus = m_seat->wlr()->keyboard_state.focused_surface == view->role().surface();
    if (m_scratchpadManager.alive()) {
      m_scratchpadManager->remove(view);
    }
    View* replacement = nullptr;
    WorkspaceGroup* group = nullptr;
    if (Workspace* workspace = view->workspace()) {
      group = workspace->group();
      // Pruning can renumber workspaces and refresh capture protection across the entire view registry.
      replacement = workspace->removeView(view, false);
      view->detachWorkspace();
    }
    const bool restoreAfterRemoval = m_displacement->homeOf(*view) != nullptr;
    m_cursor->forgetView(view);
    m_focus->forgetView(view);
    m_registry.remove(view);
    if (group != nullptr) {
      group->reconcileDynamic();
    }
    if (restoreAfterRemoval) {
      m_displacement->scheduleRestore();
    }
    if (hadKeyboardFocus) {
      m_seatFocus.clear();
      // A scratchpad's replacement can be a window its single-window mode is not showing.
      if (replacement != nullptr && replacement->onActiveWorkspace()) {
        m_focus->focusView(replacement);
      } else {
        m_focus->refocus(group != nullptr ? group->output() : nullptr);
      }
    }
  }

#if UMBRIEL_HAS_XWAYLAND
  void Server::startXwayland() {
    constexpr Logger kLog("server");
    const int inputSocket = m_eisInput->start(
        wl_display_get_event_loop(m_display),
        {
            .authenticate =
                [this](pid_t peer) { return m_xwayland != nullptr && m_xwayland->authenticateInputPeer(peer); },
            .authorize = [this](uint64_t id, std::string_view name) { m_permissions->requestInputEmulation(id, name); },
            .authorizationCancelled = [this](uint64_t id) { m_permissions->cancelInputEmulation(id); },
            .promptVisible = [this] { return m_overlays->confirmationVisible(); },
            .outputs = [this] -> const XwaylandOutputs& { return m_xwayland->outputs(); },
        }
    );
    m_xwayland = std::make_unique<Xwayland>(
        m_display, m_compositor, sceneContext(), sessionContext(), *m_layers,
        Xwayland::Hooks{
            .manage =
                [this](XwaylandWindow& window) {
                  View& view = adoptView(std::make_unique<View>(*m_viewServices, window));
                  // A reclassified window keeps its mapped surface; the replacement view catches up once it is
                  // registered.
                  if (window.xsurface()->surface->mapped && !view.mapped()) {
                    view.handleMap();
                  }
                },
            .captureBlocked = [this](const wlr_xwayland_surface* surface) -> std::optional<bool> {
              const auto view = std::ranges::find_if(m_registry.all(), [surface](const auto& entry) {
                const XwaylandRole* role = entry->role().xwayland();
                return role != nullptr && role->xsurface() == surface;
              });
              return view != m_registry.all().end() ? std::optional((*view)->capture().blocked()) : std::nullopt;
            },
            .keyboardReleased =
                [this](wlr_surface* surface) {
                  m_focus->restoreActivatedViewKeyboardFocus();
                  if (m_seatFocus.surface() == surface) {
                    m_focus->clearKeyboardFocus();
                  }
                },
        }
    );
    m_xwayland->applyCursor(m_cursor->image().theme());
    if (m_xwayland->available() && m_xwayland->setInputSocket(inputSocket)) {
      setenv("DISPLAY", m_xwayland->displayName(), 1);
    } else {
      // A creation failure already logged itself in the Xwayland constructor; only this branch is otherwise silent.
      if (m_xwayland->available()) {
        kLog.error("Xwayland could not expose its EIS input socket; X11 applications will not work");
      }
      m_xwayland.reset();
      m_eisInput->stop();
    }
  }
#endif

} // namespace umbriel
