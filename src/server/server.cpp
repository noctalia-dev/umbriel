#include "server/server.h"

#include "config/config.h"
#include "config/config_diag.h"
#include "config/config_watcher.h"
#include "config/resolve_outputs.h"
#include "config/resolve_rules.h"
#include "core/log.h"
#include "input/cursor.h"
#include "input/global_shortcuts_controller.h"
#include "input/input_capture.h"
#include "input/pointer_warp_protocol.h"
#include "input/seat.h"
#include "input/toplevel_drag.h"
#include "layer/layer_surface.h"
#include "layer/material/shell_material.h"
#include "lock/locked_hint.h"
#include "lock/session_lock.h"
#include "output/allocator.h"
#include "output/color_manager.h"
#include "output/desktop_frame.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/background_effect.h"
#include "scene/close_snapshots.h"
#include "scene/effect_registry.h"
#include "scene/scene_context.h"
#include "scene/screenshot_selection.h"
#include "scene/update_batch.h"
#include "server/actions.h"
#include "server/actions/navigation.h"
#include "server/actions/targets.h"
#include "server/backend_manager.h"
#include "server/buffer_protocols.h"
#include "server/capture_scale_protocol.h"
#include "server/clipboard_image.h"
#include "server/drm_lease.h"
#include "server/ipc.h"
#include "server/output_region_capture_protocol.h"
#include "server/permissions.h"
#include "server/renderer_recovery.h"
#include "server/screenshot.h"
#include "view/popup.h"
#include "view/view.h"
#include "view/window_protocols.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_displacement.h"
#include "workspace/workspace_group.h"
#if UMBRIEL_HAS_XWAYLAND
#include "xwayland/xwayland.h"
#endif

extern "C" {
#include <umbrielfx/render/effect.h>
}

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <format>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace umbriel {

  namespace {

    constexpr Logger kLog("server");
    constexpr size_t kWaylandClientBufferSize = 1024 * 1024;
    void applyConfiguredEnvironment() {
      for (const auto& [name, value] : config().environment.variables) {
        if (setenv(name.c_str(), value.c_str(), 1) != 0) {
          kLog.warn("failed to export environment variable {}", name);
        }
      }
    }

  } // namespace

  SessionContext Server::sessionContext() {
    return {.state = m_sessionState, .seat = m_seatFocus, .events = m_stateEvents};
  }

  SceneContext Server::sceneContext() {
    return {
        .outputs = m_desktopOutputs,
        .roots = m_sceneRoots.ref(),
        .clock = m_animations,
        .effects = m_effects,
        .closeSnapshots = m_closeSnapshots,
    };
  }

  void Server::onSessionActive(wl_listener* listener, void* /*data*/) {
    Server* self;
    self = wl_container_of(listener, self, m_sessionActive);
    self->syncSessionActive();
    if (!self->m_session->active) {
      self->m_screenshots->cancel();
      self->m_permissions->suspendInputSharing();
      return;
    }
    for (const auto& output : self->m_outputs->all()) {
      output->sessionActivated();
    }
  }

  void Server::syncSessionActive() {
    // A nested or headless compositor has no session and always counts as active.
    if (m_session != nullptr) {
      m_sessionState.setActive(m_session->active);
    }
    updateDrmLeaseState();
  }

  void Server::updateDrmLeaseState() {
    if (m_drmLeaseManager != nullptr) {
      m_drmLeaseManager->setActive(m_sessionState.interactive());
    }
  }

  Server::Server()
      : m_surfaceColors([this](wlr_surface* surface) {
          if (m_sessionState.stopping()) {
            return;
          }
          const View* view = View::fromSurface(wlr_surface_get_root_surface(surface));
          if (view == nullptr || !view->mapped()) {
            return;
          }
          if (DesktopOutput* output = view->currentOutput()) {
            output->colorChanged();
          }
        }),
        m_effects(
            m_animations, m_desktopOutputs,
            {
                .cursorPreset = [this] { return m_effectSelections.cursorSlot().effectiveName(); },
                .runtimeSelectors = [this] { return m_effectSelections.runtimeSelectors(); },
                .pointer = [this] -> std::optional<EffectPointer> {
                  if (!m_cursor.alive()) {
                    return std::nullopt;
                  }
                  const double lx = m_cursor->wlr()->x;
                  const double ly = m_cursor->wlr()->y;
                  return EffectPointer{
                      .lx = lx,
                      .ly = ly,
                      .visible = m_cursor->image().visible(),
                      .output = wlr_output_layout_output_at(m_desktopOutputs.layout(), lx, ly),
                  };
                },
                .dwellIndicator = [this] -> std::optional<DwellVisualState> {
                  return m_cursor.alive() ? m_cursor->dwell().clicker().visualState(DwellClicker::Clock::now())
                                          : std::nullopt;
                },
            }
        ),
        m_effectSelections(
            m_registry, m_desktopOutputs, m_effects, m_stateEvents,
            [this](const wlr_output* output) { return m_captureSessions->captures(output); }
        ),
        m_animations({
            .ticked = [this] { m_closeSnapshots.reap(); },
            .requestFrames =
                [this] {
                  for (const DesktopOutput* output : m_desktopOutputs.all()) {
                    wlr_output_schedule_frame(output->wlr());
                  }
                },
            .flushLayout =
                [this] {
                  for (const DesktopOutput* output : m_desktopOutputs.all()) {
                    if (WorkspaceGroup* group = m_workspaceInventory->groupOn(output)) {
                      group->flushArrange();
                    }
                  }
                },
        }),
        m_closeSnapshots(
            m_animations, m_effects, [](DesktopOutput& output) { Output::from(&output)->retireScratch(); }
        ),
        m_runtime(
            m_sessionState,
            {
                .stop = [this] { stop(); },
                .hideDesktop = [this] { m_isolation->hideForExit(); },
                .showExitFrame =
                    [this] {
                      for (const auto& output : m_outputs->all()) {
                        (void)output->advanceHandoff();
                      }
                    },
            }
        ) {
    m_nested = nestedSession();

    m_display = wl_display_create();
    if (m_display == nullptr) {
      throw std::runtime_error("failed to create wl_display");
    }
    wl_display_set_default_max_buffer_size(m_display, kWaylandClientBufferSize);

    m_backendManager = BackendManager::create(m_display, config().drm);
    if (m_backendManager == nullptr) {
      throw std::runtime_error("failed to create wlr_backend");
    }
    m_backendManager->setDrmBackendRemovedHandler([this](const wlr_backend* backend) {
      m_outputs->connectorHdrState().forgetBackend(backend);
    });
    m_backend = m_backendManager->backend();
    m_session = m_backendManager->session();

    wlr_renderer* renderer = m_backendManager->createRenderer();
    if (renderer == nullptr) {
      throw std::runtime_error("failed to create fx_renderer");
    }
    wlr_allocator* allocator = createAllocator(m_backend, renderer);
    if (allocator == nullptr) {
      throw std::runtime_error("failed to create wlr_allocator");
    }
    if (!m_backendManager->verifyOpenDevices("after allocator creation")) {
      throw std::runtime_error("renderer or allocator opened an excluded GPU");
    }
    m_renderDevice.open(renderer, allocator);
    const Desktop desktop{
        .views = m_registry,
        .layers = m_layers.ref(),
        .workspaces = m_workspaceInventory.ref(),
        .scratchpads = m_scratchpadManager.ref(),
        .overview = m_overview.ref(),
    };
    m_rendererRecovery = std::make_unique<RendererRecovery>(
        *m_backendManager, m_renderDevice, m_sessionState, sceneContext(), desktop,
        RendererRecovery::Hooks{
            .cancelScreenshots = [this] { m_screenshots->cancel(); },
            .failed = [this] { stop(); },
        }
    );
    m_rendererRecovery->watch(wl_display_get_event_loop(m_display));

    m_bufferProtocols = std::make_unique<BufferProtocols>(m_display, m_backend, renderer);

    m_effectSelections.resolveCursor();
    m_effects.prepare(renderer);
    m_compositor = wlr_compositor_create(m_display, 6, renderer);
    m_renderDevice.attachCompositor(m_compositor);
    m_bufferProtocols->watch(m_compositor);
    wlr_subcompositor_create(m_display);
    wlr_data_device_manager_create(m_display);
    if (wlr_primary_selection_v1_device_manager_create(m_display) == nullptr) {
      throw std::runtime_error("failed to create primary-selection manager");
    }
#if UMBRIEL_HAS_XWAYLAND
    const auto advertiseOutputManager = [this](const wl_client* client, const wl_global* global) {
      return m_xwayland == nullptr || m_xwayland->advertiseOutputManager(client, global);
    };
#else
    const auto advertiseOutputManager = [](const wl_client*, const wl_global*) { return true; };
#endif
    m_clientPolicy = std::make_unique<ClientPolicy>(m_display, advertiseOutputManager);
    m_drmLeaseManager = std::make_unique<DrmLeaseManager>(m_display, m_backend);
    syncSessionActive();
    wlr_viewporter_create(m_display);
    wlr_fractional_scale_manager_v1_create(m_display, 1);
    wlr_alpha_modifier_v1_create(m_display);
    wlr_presentation_create(m_display, m_backend, 2);
    m_tearingControlManager = wlr_tearing_control_manager_v1_create(m_display, 1);
    if (m_tearingControlManager == nullptr) {
      throw std::runtime_error("failed to create tearing-control manager");
    }
    m_contentTypeManager = wlr_content_type_manager_v1_create(m_display, 1);
    if (m_contentTypeManager == nullptr) {
      throw std::runtime_error("failed to create content-type manager");
    }
    if (wlr_ext_data_control_manager_v1_create(m_display, 1) == nullptr) {
      throw std::runtime_error("failed to create ext-data-control manager");
    }
    if (wlr_data_control_manager_v1_create(m_display) == nullptr) {
      throw std::runtime_error("failed to create legacy data-control manager");
    }

    m_outputs.emplace(
        sceneContext(), sessionContext(), desktop, m_displacement.ref(), m_focus.ref(), outputTopologyHooks()
    );
    m_outputs->createLayout(m_display);
    // A scene helper served by libwlroots allocates nodes too small for
    // umbrielfx's trailing fields, which renders every surface black instead of
    // failing. Refuse to build a scene on top of that.
    if (const char* mismatch = umbrielfx_scene_check_helpers(); mismatch != nullptr) {
      throw std::runtime_error(std::string("umbrielfx scene helpers are not linked correctly: ") + mismatch);
    }
    m_scene = wlr_scene_create();
    if (wlr_linux_dmabuf_v1* dmabuf = m_bufferProtocols->linuxDmabuf()) {
      wlr_scene_set_linux_dmabuf_v1(m_scene, dmabuf);
    }
    if (!m_surfaceColors.registerScene(m_scene)) {
      throw std::runtime_error("failed to register the scene's surface color resolver");
    }
    m_colorManager = std::make_unique<ColorManager>(m_display, renderer, m_surfaceColors, m_desktopOutputs);
    if (renderer->features.input_color_transform && !m_colorManager->advertised()) {
      throw std::runtime_error("failed to create color-management manager");
    }
    // Client-requested backdrop blur (ext_background_effect_v1). Created after
    // the compositor so ext-background-effect's surfaces can be looked up, and
    // before any client can bind it.
    m_backgroundEffect = std::make_unique<BackgroundEffectManager>(m_display, config().clientBlurAvailable());
    if (m_backgroundEffect->global() == nullptr) {
      throw std::runtime_error("failed to create ext-background-effect manager");
    }
    m_shellMaterial = std::make_unique<ShellMaterial>(m_display);
    applyConfiguredBlur(m_scene);
    m_desktopOutputs.setSceneLayout(wlr_scene_attach_output_layout(m_scene, m_desktopOutputs.layout()));
    m_sceneRoots.emplace(m_scene);
    const WorkspaceContext workspaceContext{
        .scene = sceneContext(),
        .session = sessionContext(),
        .desktop = desktop,
        .focus = m_focus.ref(),
        .hold = m_pointerHold,
        .displacement = m_displacement.ref(),
        .pointer = {
            .dropTargetsChanged =
                [this] {
                  if (!m_sessionState.stopping() && m_cursor.alive()) {
                    m_cursor->grab().refreshDropZonePreview();
                  }
                },
            .workspaceGone =
                [this](const Workspace* workspace) {
                  if (m_cursor.alive()) {
                    m_cursor->dragEdgeScroll().forget(workspace);
                  }
                },
            .releaseConstraint = [this] { m_cursor->constraints().clear(); },
            .sceneChanged = [this] { m_cursor->hover().refocusAfterSceneChange(); },
        },
    };
    m_workspaceInventory.emplace(workspaceContext, m_workspaceProtocol.ref(), [this] { return m_focus->output(); });
    m_scratchpadManager.emplace(
        workspaceContext,
        ScratchpadManager::Hooks{
            .launch =
                [this](const char* command, std::string_view scratchpad) {
                  m_launcher->spawn({
                      .command = command,
                      .description = "scratchpad.spawn_when_empty",
                      .activationToken = true,
                      .scratchpad = scratchpad,
                  });
                },
            .abandonGrab = [this] { m_cursor->grab().reset(); },
        }
    );
    m_hitTest.emplace(m_scene, m_sessionState, m_desktopOutputs, *m_scratchpadManager, m_pointerHold);
    m_layers.emplace(
        sceneContext(), sessionContext(), *m_shellMaterial, *m_backgroundEffect,
        LayerSurfaces::Hooks{
            .takesKeyboard =
                [this](wlr_surface* from) {
                  if (View* previous = View::fromSurface(from)) {
                    m_focus->noteSeatHandoffToLayer(previous);
                  }
                  m_focus->deactivateViews();
                },
            .keyboardReleased = [this] { m_focus->refocus(); },
            .visibilityChanged = [this] { m_idleInhibitors->refresh(); },
            .desktopStackChanged =
                [this](DesktopOutput* output) {
                  if (m_overview.alive()) {
                    m_overview->onDesktopLayerChanged(output);
                  }
                },
            .popupOpened = [this](
                               wlr_xdg_popup* popup, wlr_scene_tree* parent
                           ) { new Popup(popup, parent, nullptr, popupServices()); },
        }
    );
    m_focus.emplace(
        sessionContext(), m_desktopOutputs, desktop, wl_display_get_event_loop(m_display),
        FocusManager::PointerHooks{
            .cancelSceneRefocus = [this] { m_cursor->hover().cancelSceneRefocus(); },
            .invalidateHover = [this] { m_cursor->hover().invalidate(); },
            .releaseRuleConfinement = [this](View& view) { m_cursor->releaseRuleConfinement(view); },
            .clearFocusOverridingGrab = [this] { m_cursor->focus().clearOverridingGrab(); },
            .hoverTarget = [this] { return m_cursor->hoverRaiseTarget(); },
            .restingOn = [this] -> const View* {
              const wlr_seat* seat = m_seat->wlr();
              if (!m_pointerHold.none() || seat->drag != nullptr || seat->pointer_state.button_count != 0) {
                return nullptr;
              }
              return m_hitTest->viewAt(m_cursor->wlr()->x, m_cursor->wlr()->y).view;
            },
        }
    );
    m_displacement.emplace(
        wl_display_get_event_loop(m_display), m_desktopOutputs, m_registry, *m_workspaceInventory, *m_scratchpadManager,
        WorkspaceDisplacement::Hooks{
            .refreshSurfaceScales = [this] { m_outputs->refreshSurfaceScales(); },
            .refocus = [this] { m_focus->refocus(); },
            .windowsChanged = [this] { m_stateEvents.changed(StateEvent::Windows); },
        }
    );
    m_clientFrames.emplace(m_sessionState, desktop, m_captureSessions.ref());
    m_overlays.emplace(
        m_sceneRoots->tree(SceneRoot::Overlays), wl_display_get_event_loop(m_display), m_desktopOutputs, m_sessionState,
        m_screenshotSelection.ref(),
        Overlays::Hooks{
            .confirmationPressed = [this] { m_permissions->handlePointerPress(); },
            .confirmationLost = [this] { m_permissions->handleDialogLost(); },
        }
    );
    m_chrome.emplace(m_scene, m_desktopOutputs, *m_overlays);
    m_desktopFrame =
        std::make_unique<DesktopFrame>(sessionContext(), desktop, *m_shellMaterial, *m_focus, m_effects, *m_chrome);
    m_permissions.emplace(
        sessionContext(), m_overlays->confirmation(), m_bindings.ref(),
        Permissions::Requesters{
#if UMBRIEL_HAS_XWAYLAND
            .emulation = m_eisInput.ref(),
#endif
            .capture = m_inputCapture.ref(),
            .shortcuts = m_globalShortcuts.ref(),
        },
        [this] { m_runtime.requestExit(); }
    );
    m_effects.attachRoots(*m_sceneRoots);

    m_gammaManager = wlr_gamma_control_manager_v1_create(m_display);
    m_setGamma.notify = onSetGamma;
    wl_signal_add(&m_gammaManager->events.set_gamma, &m_setGamma);

    m_windowProtocols = std::make_unique<WindowProtocols>(
        m_display, m_registry, popupServices(),
        WindowProtocols::Hooks{
            .toplevelCreated = [this](wlr_xdg_toplevel* toplevel) -> View& {
              return adoptView(std::make_unique<View>(*m_viewServices, toplevel));
            },
        }
    );

    m_layers->connect(m_display);

    m_foreignToplevelManager = wlr_foreign_toplevel_manager_v1_create(m_display);
    m_extForeignToplevelList = wlr_ext_foreign_toplevel_list_v1_create(m_display, 1);

    m_workspaceProtocol.emplace(m_display, *m_focus);

    m_idleInhibitors.emplace(m_display, m_sessionState);

    wlr_screencopy_manager_v1_create(m_display);
    wlr_ext_output_image_capture_source_manager_v1_create(m_display, 1);
    m_captureSessions.emplace(
        m_display, m_registry, m_clientFrames.ref(), m_seatFocus,
        CaptureSessions::Hooks{
            .regionOutput = OutputRegionCaptureProtocol::outputFromSource,
            .outputCaptureChanged = [this](wlr_output* output) { refreshScreenCast(output); },
            .sessionEnded =
                [this] {
                  for (const auto& output : m_outputs->all()) {
                    output->captures().captureEnded();
                  }
                },
            .renderer = [this] { return m_renderDevice.renderer(); },
            .allocator = [this] { return m_renderDevice.allocator(); },
        }
    );
    m_captureScaleProtocol = std::make_unique<CaptureScaleProtocol>(*this);
    m_outputRegionCaptureProtocol = std::make_unique<OutputRegionCaptureProtocol>(*this);
    m_toplevelIconProtocol.emplace(m_display);

    m_outputs->connect(m_display, m_backend);

    m_activation.emplace(m_display, m_desktopOutputs, sessionContext(), desktop, *m_focus);
#if UMBRIEL_HAS_XWAYLAND
    m_launcher.emplace(*m_activation, [this] { return m_xwayland != nullptr ? m_xwayland->displayName() : nullptr; });
#else
    m_launcher.emplace(*m_activation, []() -> const char* { return nullptr; });
#endif

    m_actions.emplace(desktop, m_desktopOutputs, [this](const Keybind& bind, std::string* error) {
      const ActionHandlerFn handler = actionHandlerFor(bind.action);
      return handler != nullptr && handler(*this, bind, error);
    });
    createInput(desktop);
    m_overview.emplace(
        sessionContext(), sceneContext(), desktop, *m_focus,
        SurfaceTraits{.colors = m_surfaceColors, .backgroundEffects = *m_backgroundEffect}, overviewHooks()
    );
    m_isolation.emplace(
        m_sessionState, sceneContext(), *m_focus, *m_overview, *m_overlays,
        SessionIsolation::Hooks{
            .cancelGestures = [this] { m_gestures->cancelActive(); },
            .releasePointer =
                [this] {
                  m_cursor->grab().reset();
                  m_cursor->constraints().clear();
                },
            .visibilityChanged = [this] { m_idleInhibitors->refresh(); },
        }
    );
    m_lock.emplace(
        sceneContext(), sessionContext(), *m_isolation, *m_permissions, *m_screenshots,
        LockController::Hooks{
            .lockHeld =
                [this](bool held) {
                  m_sessionState.setLocking(held);
                  updateDrmLeaseState();
                },
            .visibilityChanged = [this] { m_idleInhibitors->refresh(); },
            .endCompositor = [this] { stop(); },
        }
    );
    m_lock->connect(m_display);
    m_targets = std::make_unique<ActionTargets>(desktop, *m_focus, m_desktopOutputs, *m_cursor->wlr());
    m_navigation = std::make_unique<Navigation>(desktop, *m_focus, *m_cursor, m_desktopOutputs);
    m_configReload = std::make_unique<ConfigReload>(
        desktop, *m_focus, *m_outputs,
        ConfigReload::Input{
            .keyboards = *m_keyboards,
            .pointers = *m_pointers,
            .tablets = *m_tabletDevices,
            .touch = *m_touchDevices,
            .seat = *m_seat,
            .cursor = *m_cursor,
            .gestures = *m_gestures,
            .bindings = *m_bindings,
        },
        ConfigReload::Rendering{
            .scene = m_scene,
            .renderer = [this] { return m_renderDevice.renderer(); },
            .effects = m_effects,
            .selections = m_effectSelections,
            .backgroundEffect = *m_backgroundEffect,
        },
        configReloadHooks()
    );
    createViewServices(desktop);
    m_keyboardFocusChange.notify = onKeyboardFocusChange;
    wl_signal_add(&m_seat->wlr()->keyboard_state.events.focus_change, &m_keyboardFocusChange);

    m_newOutput.notify = onNewOutput;
    wl_signal_add(&m_backend->events.new_output, &m_newOutput);
    m_newInput.notify = onNewInput;
    wl_signal_add(&m_backend->events.new_input, &m_newInput);

    wlr_log(WLR_INFO, "mod key: %s (%s session)", m_nested ? "Alt" : "Super", m_nested ? "nested" : "native");
    kLog.info("mod key: {} ({} session)", m_nested ? "Alt" : "Super", m_nested ? "nested" : "native");
  }

  void Server::createScreenshots() {
    const auto scope = [this] { return screenshotScope(m_sessionState, m_lock->session(), m_session); };
    m_screenshotSelection.emplace(
        m_sceneRoots->tree(SceneRoot::Overlays), *m_cursor->wlr(),
        ScreenshotSelection::Hooks{
            .input =
                [this, scope] {
                  return scope() == ScreenshotScope::Desktop ? m_cursor->selectionInput() : SelectionInput::Blocked;
                },
            .modifiers = [this] { return m_bindings->modifiers(); },
            .spaceHeld = [this] { return m_keyboards->holdsKeysym(XKB_KEY_space); },
            .begun = [this] { m_cursor->beginSelection(); },
            .cursorChanged =
                [this] {
                  if (!m_sessionState.stopping()) {
                    m_cursor->updateRegionCursor();
                  }
                },
        }
    );
    m_screenshots = std::make_unique<Screenshots>(
        m_display, *m_screenshotSelection, m_desktopOutputs, *m_cursor, m_sceneRoots->tree(SceneRoot::Lock),
        Screenshots::Hooks{
            .scope = scope,
            .renderer = [this] { return m_renderDevice.renderer(); },
            .focusedWindow = [this] { return m_focus->window(); },
            .pipe = [this](
                        const std::string& command, int image
                    ) { m_launcher->spawn({.command = command.c_str(), .activationToken = true, .stdinFd = image}); },
            .copy = [this](int image) { setClipboardImage(m_seat->wlr(), m_display, image); },
            .admits = [this](
                          const wl_client* client
                      ) { return ScreenshotProtocol::admits(client, m_clientPolicy->securityContext(client)); },
        }
    );
  }

  Server::~Server() {
    m_runtime.clearEnvironment();
    m_lock->stopGreeter();
    m_screenshots->cancel();
    m_sessionState.stop();
    updateDrmLeaseState();
    if (m_globalShortcuts->running()) {
      m_globalShortcuts->stop();
      wl_display_flush_clients(m_display);
    }
    m_inputCapture->stop();
    m_captureScaleProtocol.reset();
    m_outputRegionCaptureProtocol.reset();
    m_pointerWarpProtocol.reset();
    if (m_sessionActive.link.next != nullptr) {
      wl_list_remove(&m_sessionActive.link);
    }
    m_cursor->grab().finishToplevelDrag(false);
    m_runtime.stopWatchingExit();
    m_rendererRecovery.reset();
    m_displacement->stop();
    m_clientFrames->stop();
    wl_list_remove(&m_newOutput.link);
    wl_list_remove(&m_newInput.link);
    m_windowProtocols->disconnect();
    m_layers->disconnect();
    m_lock->disconnect();
    m_shortcutsInhibitors->disconnect();
    m_captureSessions->disconnect();
    m_activation.reset();
    wl_list_remove(&m_setGamma.link);
    m_outputs->disconnect();
    wl_list_remove(&m_keyboardFocusChange.link);
    // Scratchpad workspaces reference their output's group and their windows; park them while both still exist.
    if (m_scratchpadManager.alive()) {
      for (const auto& output : m_outputs->all()) {
        m_scratchpadManager->releaseOutput(output.get());
      }
    }
    m_configWatcher.reset();
    m_stateEvents.setListener({});
    m_ipc.reset();
    // Each snapshot destroys its own scene tree.
    m_closeSnapshots.clear();
    m_overview->shutdown();
    m_lock->clear();
    m_layers->clear();
    m_focus->cancelHoverRaise();
    m_registry.clear();
    m_overview.reset();
    m_sessionState.dismantle();
#if UMBRIEL_HAS_XWAYLAND
    // After the views, which hold listeners on X11 surfaces, and before the seat, which unmanaged X11 windows release
    // keyboard focus through. The Xwayland client itself goes with the other Wayland clients below.
    m_xwayland.reset();
#endif
    destroyInput();
    m_outputs->clear();
    m_workspaceInventory->clearParked();
    m_workspaceProtocol.reset();
    m_inputMethodRelay.reset();
    m_seatFocus.detach();
    m_seat.reset();
    // Holds listeners on the wlr_cursor's gesture signals. wlr_cursor_destroy
    // asserts its signal lists are empty, so this must precede the cursor.
    m_gestures.reset();
    m_desktopOutputs.setPointer(nullptr);
    m_cursor.reset();
    m_bindings.reset();
    m_shortcutsInhibitors.reset();

    if (m_startupRulesTimer != nullptr) {
      wl_event_source_remove(m_startupRulesTimer);
      m_startupRulesTimer = nullptr;
    }
    for (wl_event_source*& source : m_signalSources) {
      if (source != nullptr) {
        wl_event_source_remove(source);
        source = nullptr;
      }
    }
    wl_display_destroy_clients(m_display);
    m_clientPolicy.reset();
    m_toplevelIconProtocol.reset();
    // Clients take their inhibitors with them.
    m_idleInhibitors.reset();
    m_drmLeaseManager.reset();
    m_colorManager.reset();
    m_backgroundEffect.reset();
    m_shellMaterial.reset();
    m_bufferProtocols.reset();
    // Ipc and portal teardown above can still report screen cast and approval changes.
    m_permissions.reset();
    // Chrome components destroy scene nodes in their destructors, so they must go before the scene tree does; otherwise
    // the destructor body frees the nodes and the member destructors touch already-freed memory.
    m_chrome.reset();
    m_overlays.reset();
    m_displacement.reset();
    m_scratchpadManager.reset();
    wlr_scene_node_destroy(&m_scene->tree.node);
    m_effects.clear();
    m_renderDevice.destroy();
    m_backendManager.reset();
    m_backend = nullptr;
    m_session = nullptr;
    wl_display_destroy(m_display);
  }

  bool Server::startGreeter(const char* executable) {
    m_sessionState.setLogin();
    m_outputs->setGreeterLayout(readGreeterLayout(std::getenv("UMBRIEL_GREETER_OUTPUTS")));
    unsetenv("UMBRIEL_GREETER_OUTPUTS");
    m_clientPolicy->restrictToGreeter();
    if (!startBackend()) {
      return false;
    }
    m_sessionState.started();
    return m_lock->startLogin(executable);
  }

  bool Server::startBackend() {
    if (!m_nested && m_session != nullptr && m_backendManager->native()) {
      m_runtime.handoff().connectManager();
    }
    m_keyboards->refreshSystemKeymap();
    if (!wlr_backend_start(m_backend)) {
      wlr_log(WLR_ERROR, "failed to start backend");
      return false;
    }
    m_backendManager->markStarted();
    m_outputs->placeForGreeter();
    if (m_runtime.handoff().connected()
        && (!m_session->active || std::ranges::none_of(m_outputs->all(), [](const auto& output) {
             return output->wlr() && output->wlr()->enabled;
           }))) {
      kLog.error("no active output for login handoff");
      return false;
    }
    m_runtime.handoff().ready();
    syncSessionActive();
    if (m_session != nullptr) {
      m_sessionActive.notify = onSessionActive;
      wl_signal_add(&m_session->events.active, &m_sessionActive);
    }

    // Every fork must clear the signal mask installed by the event loop before exec.
    wl_event_loop* loop = wl_display_get_event_loop(m_display);
    m_signalSources[0] = wl_event_loop_add_signal(loop, SIGINT, onTerminateSignal, this);
    m_signalSources[1] = wl_event_loop_add_signal(loop, SIGTERM, onTerminateSignal, this);
    return m_signalSources[0] != nullptr && m_signalSources[1] != nullptr;
  }

  bool Server::start(const char* startupCmd) {
    const std::string desktopId = std::getenv("UMBRIEL_DESKTOP_ID") ?: "";
    unsetenv("UMBRIEL_DESKTOP_ID");
    unsetenv("UMBRIEL_DESKTOP_CONFIG");
    if (!desktopId.empty()
        && (desktopId == "umbriel"
            || desktopId.size() > 63
            || desktopId.front() < 'a'
            || desktopId.front() > 'z'
            || desktopId.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos)) {
      kLog.error("invalid UMBRIEL_DESKTOP_ID");
      return false;
    }

    wl_event_loop* loop = wl_display_get_event_loop(m_display);
    if (!m_runtime.prepare(loop, m_nested, desktopId)) {
      return false;
    }
    const char* socket = wl_display_add_socket_auto(m_display);
    if (socket == nullptr) {
      wlr_log(WLR_ERROR, "failed to add Wayland socket");
      return false;
    }
    m_launcher->setWaylandDisplay(socket);
    if (!startBackend()) {
      return false;
    }

    // Move the mouse cursor to the first output with "focus_at_startup" enabled, if any.
    for (const auto& output : m_outputs->all()) {
      const OutputRule* rule = findOutputRule(config(), output->identity());
      if (rule == nullptr || !rule->focusAtStartup || !output->desktopEnabled()) {
        continue;
      }
      wlr_box box{};
      wlr_output_layout_get_box(m_desktopOutputs.layout(), output->wlr(), &box);
      if (box.width <= 0 || box.height <= 0) {
        continue;
      }
      m_cursor->warpToPreservingFocus(box.x + box.width / 2.0, box.y + box.height / 2.0);
      break;
    }

    if (!m_nested) {
      m_runtime.detectServiceManager(*m_launcher);
    }
    unsetenv("NOTIFY_SOCKET");

    // Point new clients at us. Drop WAYLAND_SOCKET so children do not keep the
    // parent compositor connection (libwayland prefers it over WAYLAND_DISPLAY).
    setenv("WAYLAND_DISPLAY", socket, true);
    unsetenv("WAYLAND_SOCKET");
    kLog.info("running on WAYLAND_DISPLAY={}", socket);

    m_clientFrames->start(wl_display_get_event_loop(m_display));
    setenv(
        "UMBRIEL_SOCKET", (std::string(std::getenv("XDG_RUNTIME_DIR") ?: "") + "/umbriel-" + socket + ".sock").c_str(),
        true
    );
    m_ipc = std::make_unique<Ipc>(*this, socket);
    m_stateEvents.setListener([this](StateEvent what) { m_ipc->stateChanged(what); });
    setenv("XDG_CURRENT_DESKTOP", desktopId.empty() ? "umbriel" : (desktopId + ":umbriel").c_str(), 1);
    setenv("XDG_SESSION_DESKTOP", desktopId.empty() ? "umbriel" : desktopId.c_str(), 1);
    setenv("XDG_SESSION_TYPE", "wayland", 1);

    // Export cursor settings so X11 clients and toolkit clients pick up the
    // compositor's configured cursor.
    const auto& cursorCfg = config().input.cursor;
    const std::string cursorSize = std::to_string(cursorCfg.size);
    setenv("XCURSOR_SIZE", cursorSize.c_str(), 1);
    if (!cursorCfg.theme.empty()) {
      setenv("XCURSOR_THEME", cursorCfg.theme.c_str(), 1);
    }

    startInputSharing();

#if UMBRIEL_HAS_XWAYLAND
    // Create the Xwayland server before session services and autostart so X11
    // applications can connect. It starts lazily: the X display socket exists
    // now, and Xwayland itself spawns when the first X client connects.
    if (config().general.xwayland) {
      startXwayland();
    }
#endif

    // Wait before applying configured values locally, so the importer keeps
    // the inherited PATH and bus addresses. Readiness and autostart must not
    // release session services until these imports have completed.
    if (!m_nested && !m_runtime.publishEnvironment()) {
      return false;
    }
    if (!m_nested && m_session != nullptr && m_backendManager->native()) {
      m_lock->createHint(loop);
    }
    applyConfiguredEnvironment();

    // Initial libinput switch events are dispatched synchronously inside
    // wlr_backend_start(). Publish their settled aggregate only after IPC and
    // the configured child environment are ready.
    m_switches->start();

    m_sessionState.started();
    m_startupRulesTimer = wl_event_loop_add_timer(loop, onStartupRulesTimer, this);
    if (m_startupRulesTimer != nullptr) {
      wl_event_source_timer_update(m_startupRulesTimer, kStartupRuleDurationMs);
    }

#ifdef UMBRIEL_HARNESS
    // Harness builds only: UMBRIEL_CONFIG_WATCH=0 turns the config file watcher off.
    const char* watchSetting = std::getenv("UMBRIEL_CONFIG_WATCH");
    const bool watchConfig = watchSetting == nullptr || std::strcmp(watchSetting, "0") != 0;
#else
    constexpr bool watchConfig = true;
#endif
    if (watchConfig) {
      m_configWatcher = std::make_unique<ConfigWatcher>(wl_display_get_event_loop(m_display), [this] {
        m_configReload->apply(reloadConfig());
      });
      m_configWatcher->watch(configWatchPaths());
    }
    if (config().general.showCheatsheet) {
      m_overlays->cheatsheet().showOnStartup();
    }
    showConfigDiagnostics();
    if (!m_runtime.reportReady()) {
      return false;
    }
    if (startupCmd != nullptr) {
      m_launcher->spawn({.command = startupCmd});
    }
    for (const std::string& command : config().general.autostart) {
      m_launcher->spawn({.command = command.c_str()});
    }
    return true;
  }

  ConfigReload::Hooks Server::configReloadHooks() {
    return {
        .cancelPreview = [this] { m_outputs->preview().cancel(); },
        .shortcutsChanged = [this] { m_globalShortcuts->refreshConfig(); },
#if UMBRIEL_HAS_XWAYLAND
        .generalChanged =
            [this] {
              if (m_xwayland != nullptr) {
                m_xwayland->updatePrimaryOutput();
              }
            },
#endif
        .themeChanged =
            [this] {
              if (m_ipc != nullptr) {
                m_ipc->events().changed(IpcEvent::Theme);
              }
            },
        .backdropChanged =
            [this] {
              m_chrome->markDirty(Dirty::Backdrop);
              if (m_sessionState.hidden()) {
                m_lock->updateBlank();
              }
            },
        .chromeStale = [this](Dirty what) { m_chrome->markDirty(what); },
        .loadEnded =
            [this] {
              showConfigDiagnostics();
              if (m_configWatcher != nullptr) {
                m_configWatcher->watch(configWatchPaths());
              }
            },
    };
  }

  void Server::showConfigDiagnostics() {
    std::vector<ConfigDiagnostic> diagnostics = configDiagnostics();
#if UMBRIEL_HAS_XWAYLAND
    if (config().general.xwayland && m_xwayland == nullptr) {
      // Derived from runtime state rather than recorded while reading the configuration, so it is re-drawn on every
      // reload; the failure itself is logged once, where it happens.
      ConfigDiagnostic diagnostic;
      diagnostic.severity = ConfigDiagnostic::Severity::Warning;
      diagnostic.message =
          "general.xwayland is enabled, but the Xwayland server could not be created; X11 applications will not work";
      diagnostics.push_back(std::move(diagnostic));
    }
#endif
    m_overlays->banner().show(diagnostics);
  }

  int Server::onTerminateSignal(int signal, void* data) {
    kLog.info("received signal {}, shutting down", signal);
    static_cast<Server*>(data)->stop();
    return 0;
  }

  void Server::run() {
    wl_display_run(m_display);
    // Only a controlled stop can still use the backend. A revoked seat must never hold up logout.
    if (!m_sessionState.stopping()) {
      return;
    }
    // Ignore client input while dispatching device releases on the outgoing seat.
    m_runtime.handOver();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
    while (m_session == nullptr || (m_backendManager->session() != nullptr && m_session->active)) {
      bool complete = true;
      for (const auto& output : m_outputs->all()) {
        if (!output->advanceHandoff()) {
          complete = false;
        }
      }
      const auto remaining =
          std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
      if (complete
          || remaining.count() <= 0
          || wl_event_loop_dispatch(wl_display_get_event_loop(m_display), static_cast<int>(remaining.count())) < 0) {
        for (const auto& output : m_outputs->all()) {
          output->boundary().finishHandoff();
        }
        m_runtime.handoff().retire(wl_display_get_event_loop(m_display));
        break;
      }
    }
  }

  void Server::stop() {
    m_sessionState.stop();
    m_lock->stopGreeter();
    m_permissions->suspendGlobalShortcuts();
    wl_display_flush_clients(m_display);
    updateDrmLeaseState();
    wl_display_terminate(m_display);
  }

  uint32_t Server::modKey() const { return config().general.modMask(); }

  bool Server::settled() const {
    if (m_animations.active()) {
      return false;
    }
    // A window whose latest configure is still queued, or not yet acknowledged and committed, has not drawn the state
    // the compositor asked for.
    for (const auto& view : m_registry.all()) {
      if (view->effectBindings().selectionPending()) {
        return false;
      }
      if (view->mapped() && view->role().configureOutstanding()) {
        return false;
      }
    }
    for (const DesktopOutput* output : m_desktopOutputs.all()) {
      const WorkspaceGroup* group = m_workspaceInventory->groupOn(output);
      if (group == nullptr) {
        continue;
      }
      for (size_t index = 0; index < group->workspaceCount(); ++index) {
        if (const Workspace* workspace = group->workspaceAt(index);
            workspace != nullptr && workspace->arrangePending()) {
          return false;
        }
      }
    }
    return !m_scratchpadManager.alive()
        || std::ranges::none_of(m_scratchpadManager->pads().workspaces(), [](const Workspace* workspace) {
             return workspace->arrangePending();
           });
  }

} // namespace umbriel
