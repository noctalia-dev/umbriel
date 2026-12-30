#include "server/server.h"

#include "config/config.h"
#include "config/config_diag.h"
#include "config/config_watcher.h"
#include "config/resolve_outputs.h"
#include "config/resolve_rules.h"
#include "core/application_scope.h"
#include "core/color.h"
#include "core/fdlimit.h"
#include "core/log.h"
#include "core/process.h"
#include "core/tracy.h"
#include "input/cursor.h"
#include "input/eis.h"
#include "input/gestures.h"
#include "input/global_shortcuts_controller.h"
#include "input/input_capture.h"
#include "input/keyboard.h"
#include "input/keyboard_leds.h"
#include "input/seat.h"
#include "input/text_input.h"
#include "layer/layer_surface.h"
#include "layer/material/shell_material.h"
#include "lock/locked_hint.h"
#include "lock/session_lock.h"
#include "output/color_manager.h"
#include "output/frame_schedule.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/background_effect.h"
#include "scene/effect_registry.h"
#include "scene/hint_rect.h"
#include "scene/scene_context.h"
#include "scene/screenshot_selection.h"
#include "scene/update_batch.h"
#include "server/actions/navigation.h"
#include "server/actions/targets.h"
#include "server/activation.h"
#include "server/allocator.h"
#include "server/backend_manager.h"
#include "server/capture_scale_protocol.h"
#include "server/clipboard_image.h"
#include "server/dmabuf_implicit_barrier.h"
#include "server/drm_lease.h"
#include "server/ipc.h"
#include "server/keyboards.h"
#include "server/output_region_capture_protocol.h"
#include "server/overlays.h"
#include "server/permissions.h"
#include "server/pointer_devices.h"
#include "server/pointer_warp_protocol.h"
#include "server/screenshot.h"
#include "server/switches.h"
#include "server/syncobj_acquire_barrier.h"
#include "server/syncobj_bufferless_commit.h"
#include "server/syncobj_superseded_release.h"
#include "server/syncobj_unmap_release.h"
#include "server/tablet_devices.h"
#include "server/toplevel_icon_protocol.h"
#include "server/touch_devices.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_displacement.h"
#include "xwayland/window.h"
#include "xwayland/xwayland.h"

extern "C" {
#include <umbrielfx/render/effect.h>
}

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <format>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>
#include <xkbcommon/xkbcommon-keysyms.h>

namespace umbriel {

  namespace {

    constexpr Logger kLog("server");
    constexpr size_t kWaylandClientBufferSize = 1024 * 1024;
    // Security-context clients only receive reviewed, ordinary application
    // protocols. New globals stay unavailable until they are classified here.
    // [[security_context_rule]] widens the set for matching clients.
    constexpr std::array<std::string_view, 35> kAllowedSecurityContextGlobals{
        "wl_shm",
        "wl_drm",
        "zwp_linux_dmabuf_v1",
        "wp_linux_drm_syncobj_manager_v1",
        "wl_compositor",
        "wl_subcompositor",
        "wl_data_device_manager",
        "zwp_primary_selection_device_manager_v1",
        "wp_viewporter",
        "wp_fractional_scale_manager_v1",
        "wp_alpha_modifier_v1",
        "wp_presentation",
        "wp_tearing_control_manager_v1",
        "wp_content_type_manager_v1",
        "wl_output",
        "wp_color_manager_v1",
        "xdg_wm_base",
        "xdg_toplevel_tag_manager_v1",
        "xdg_toplevel_drag_manager_v1",
        "zxdg_exporter_v2",
        "xdg_wm_dialog_v1",
        "zxdg_decoration_manager_v1",
        "org_kde_kwin_server_decoration_manager",
        "zwp_relative_pointer_manager_v1",
        "zwp_pointer_constraints_v1",
        "wp_pointer_warp_v1",
        "zwp_pointer_gestures_v1",
        "zwp_tablet_manager_v2",
        "zwp_idle_inhibit_manager_v1",
        "zwp_keyboard_shortcuts_inhibit_manager_v1",
        "xdg_activation_v1",
        "wl_seat",
        "wp_cursor_shape_manager_v1",
        "zwp_text_input_manager_v3",
        "ext_background_effect_manager_v1",
    };

    bool isAllowedSecurityContextGlobal(std::string_view interface) {
      return std::ranges::find(kAllowedSecurityContextGlobals, interface) != kAllowedSecurityContextGlobals.end();
    }

    struct ClientGlobalPolicy {
      wl_listener destroy{};
      bool advertiseDecorationManagers = true;
      bool advertisePrimarySelection = true;
      // Resolved on first use: security-context metadata is attached after the client-created signal.
      std::optional<std::vector<std::string>> securityContextGlobals;
      std::optional<bool> advertiseScreenshots;
    };

    void onClientGlobalPolicyDestroy(wl_listener* listener, void* /*data*/) {
      ClientGlobalPolicy* policy;
      policy = wl_container_of(listener, policy, destroy);
      wl_list_remove(&policy->destroy.link);
      delete policy;
    }

    ClientGlobalPolicy* attachClientGlobalPolicy(wl_client* client) {
      auto* policy = new ClientGlobalPolicy{};
      policy->advertiseDecorationManagers = config().appearance.preferNoCsd;
      policy->advertisePrimarySelection = config().input.middleClickPaste;
      policy->destroy.notify = onClientGlobalPolicyDestroy;
      wl_client_add_destroy_listener(client, &policy->destroy);
      return policy;
    }

    ClientGlobalPolicy* clientGlobalPolicy(const wl_client* client) {
      wl_listener* listener =
          wl_client_get_destroy_listener(const_cast<wl_client*>(client), onClientGlobalPolicyDestroy);
      if (listener == nullptr) {
        return attachClientGlobalPolicy(const_cast<wl_client*>(client));
      }
      ClientGlobalPolicy* policy;
      policy = wl_container_of(listener, policy, destroy);
      return policy;
    }

    void onClientCreated(wl_listener* /*listener*/, void* data) {
      attachClientGlobalPolicy(static_cast<wl_client*>(data));
    }

    bool filterGlobal(const wl_client* client, const wl_global* global, void* data) {
      auto* server = static_cast<Server*>(data);
      const wl_interface* interface = wl_global_get_interface(global);
      if (interface == nullptr) {
        return true;
      }
      const std::string_view interfaceName(interface->name);
      // A global filter is consulted both when a global is advertised and when
      // it is bound, so each client's decisions must remain stable for its
      // entire connection.
      ClientGlobalPolicy* policy = clientGlobalPolicy(client);
      if (interfaceName == "umbriel_screen_capture_manager_v1" || interfaceName == "umbriel_screenshot_handler_v1") {
        if (!policy->advertiseScreenshots.has_value()) {
          policy->advertiseScreenshots = ScreenshotProtocol::admits(client, server->clientSecurityContext(client));
        }
        return *policy->advertiseScreenshots;
      }
      if (const wlr_security_context_v1_state* context = server->clientSecurityContext(client);
          context != nullptr && !isAllowedSecurityContextGlobal(interfaceName)) {
        // Nested contexts stay blocked unconditionally: per-app grants are only
        // trustworthy while labels originate from unrestricted clients.
        if (interfaceName == "wp_security_context_manager_v1") {
          return false;
        }
        if (!policy->securityContextGlobals) {
          policy->securityContextGlobals =
              securityContextRuleGlobals(config(), context->sandbox_engine, context->app_id);
        }
        if (std::ranges::find(*policy->securityContextGlobals, interfaceName)
            == policy->securityContextGlobals->end()) {
          return false;
        }
      }
      if (interfaceName == "zwp_primary_selection_device_manager_v1") {
        return policy->advertisePrimarySelection;
      }
      if (interfaceName == "zxdg_decoration_manager_v1" || interfaceName == "org_kde_kwin_server_decoration_manager") {
        return policy->advertiseDecorationManagers;
      }
      if (interfaceName == "zxdg_output_manager_v1" && server->xwayland() != nullptr) {
        return server->xwayland()->advertiseOutputManager(client, global);
      }
      return true;
    }

    void applyConfiguredEnvironment() {
      for (const auto& [name, value] : config().environment.variables) {
        if (setenv(name.c_str(), value.c_str(), 1) != 0) {
          kLog.warn("failed to export environment variable {}", name);
        }
      }
    }

  } // namespace

  void Server::inputCaptureStateChanged(bool active) {
    if (m_sessionState.stopping()) {
      return;
    }
    if (active && m_globalShortcuts != nullptr) {
      m_permissions->failGlobalShortcuts();
      m_globalShortcuts->suspend();
    }
    const uint32_t capabilities = active ? m_inputCapture->capabilities() : m_inputCaptureCapabilities;
    m_inputCaptureCapabilities = active ? capabilities : 0;
    m_bindings.pendingReleases().clearForCapture((capabilities & 1U) != 0, (capabilities & 2U) != 0);
    if ((capabilities & 1U) != 0) {
      for (const auto& keyboard : m_keyboards->all()) {
        keyboard->prepareInputCapture(!active);
      }
      if (active) {
        m_seatFocus.clear();
        m_seat->notifyPointerModifiers(true);
      } else if (!m_sessionState.hidden()) {
        m_focus->refocus();
        if (m_eisInput != nullptr) {
          if (wlr_keyboard* keyboard = wlr_seat_get_keyboard(m_seat->wlr()); keyboard != nullptr) {
            m_eisInput->updateModifiers(keyboard->modifiers);
          }
        }
      }
    }
    if ((capabilities & 2U) != 0 && m_cursor != nullptr) {
      m_cursor->setInputCaptured(active);
    }
  }

  wlr_allocator* Server::displayGpuAllocator(wlr_backend* outputBackend) {
    return m_displayGpuAllocators.get(outputBackend, m_allocator, m_renderer);
  }

  bool Server::physicalInputDevice(const wlr_input_device* device) const {
    return device != nullptr
        && (m_eisInput == nullptr || !m_eisInput->ownsDevice(device))
        && (m_pointers == nullptr || !m_pointers->isVirtual(device));
  }

  void Server::onSessionActive(wl_listener* listener, void* /*data*/) {
    Server* self;
    self = wl_container_of(listener, self, m_sessionActive);
    self->m_sessionState.setActive(self->m_session->active);
    self->updateDrmLeaseState();
    if (!self->m_session->active) {
      self->m_screenshots->cancel();
      self->m_permissions->failGlobalShortcuts();
      if (self->m_globalShortcuts != nullptr) {
        self->m_globalShortcuts->suspend();
      }
      if (self->m_inputCapture != nullptr) {
        self->m_inputCapture->suspend();
      }
      if (self->m_permissions->captureApprovalPending()) {
        self->m_permissions->dismissConfirmation();
      }
    }
  }

  void Server::updateDrmLeaseState() {
    if (m_drmLeaseManager != nullptr) {
      m_drmLeaseManager->setActive(m_sessionState.interactive());
    }
  }

  const wlr_security_context_v1_state* Server::clientSecurityContext(const wl_client* client) const {
    if (m_securityContextManager == nullptr) {
      return nullptr;
    }
    return wlr_security_context_manager_v1_lookup_client(m_securityContextManager, client);
  }

  ContentType Server::surfaceContentType(wlr_surface* surface) const {
    if (m_contentTypeManager == nullptr || surface == nullptr) {
      return ContentType::None;
    }
    switch (wlr_surface_get_content_type_v1(m_contentTypeManager, surface)) {
    case WP_CONTENT_TYPE_V1_TYPE_PHOTO:
      return ContentType::Photo;
    case WP_CONTENT_TYPE_V1_TYPE_VIDEO:
      return ContentType::Video;
    case WP_CONTENT_TYPE_V1_TYPE_GAME:
      return ContentType::Game;
    case WP_CONTENT_TYPE_V1_TYPE_NONE:
    default:
      return ContentType::None;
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
        m_effects(*this), m_animations({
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
                                      if (WorkspaceGroup* group = m_workspaceInventory.groupOn(output)) {
                                        group->flushArrange();
                                      }
                                    }
                                  },
                          }),
        m_closeSnapshots(
            m_animations, m_effects, [](DesktopOutput& output) { Output::from(&output)->scheduleScratchRetirement(); }
        ),
        m_workspaceInventory(
            m_desktopOutputs,
            {
                .focusedOutput = [this] { return m_outputs.focused(); },
                .createParked =
                    [this](std::string id, ResolvedWorkspace resolved, WorkspaceDeclaration declaration) {
                      wlr_ext_workspace_handle_v1* handle = createWorkspaceHandle(m_workspaceManager, id);
                      return std::make_unique<Workspace>(
                          *this, handle, std::move(id), std::move(resolved), std::move(declaration)
                      );
                    },
                .changed = [this] { m_stateEvents.changed(StateEvent::Workspaces); },
            }
        ),
        m_runtime(
            m_sessionState,
            {
                .stop = [this] { stop(); },
                .hideDesktop =
                    [this] {
                      m_sessionState.hide();
                      m_focus->clearNormalFocus();
                    },
                .showExitFrame =
                    [this] {
                      for (const auto& output : m_outputs.all()) {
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
    m_protocolLogger = wl_display_add_protocol_logger(m_display, onProtocolMessage, this);
    if (m_protocolLogger == nullptr) {
      throw std::runtime_error("failed to register Wayland protocol logger");
    }
    wl_display_set_default_max_buffer_size(m_display, kWaylandClientBufferSize);
    m_clientCreated.notify = onClientCreated;
    wl_display_add_client_created_listener(m_display, &m_clientCreated);

    m_backendManager = BackendManager::create(m_display, config().drm);
    if (m_backendManager == nullptr) {
      throw std::runtime_error("failed to create wlr_backend");
    }
    m_backendManager->setDrmBackendRemovedHandler([this](const wlr_backend* backend) {
      m_outputs.connectorHdrState().forgetBackend(backend);
    });
    m_backend = m_backendManager->backend();
    m_session = m_backendManager->session();

    m_renderer = m_backendManager->createRenderer();
    if (m_renderer == nullptr) {
      throw std::runtime_error("failed to create fx_renderer");
    }
    m_rendererLost.notify = onRendererLost;
    wl_signal_add(&m_renderer->events.lost, &m_rendererLost);

    if (!wlr_renderer_init_wl_shm(m_renderer, m_display)) {
      throw std::runtime_error("failed to initialize wl_shm");
    }

    const int drmFd = wlr_renderer_get_drm_fd(m_renderer);
    wlr_linux_dmabuf_v1* linuxDmabuf = nullptr;
    if (wlr_renderer_get_texture_formats(m_renderer, WLR_BUFFER_CAP_DMABUF) != nullptr && drmFd >= 0) {
      if (wlr_drm_create(m_display, m_renderer) == nullptr) {
        kLog.warn("failed to create legacy wl_drm global");
      }
      linuxDmabuf = wlr_linux_dmabuf_v1_create_with_renderer(m_display, 4, m_renderer);
      if (linuxDmabuf == nullptr) {
        throw std::runtime_error("failed to create linux-dmabuf global");
      }
    }

    const bool explicitSync = drmFd >= 0 && m_renderer->features.timeline && m_backend->features.timeline;
    if (explicitSync) {
      if (wlr_linux_drm_syncobj_manager_v1_create(m_display, 1, drmFd) == nullptr) {
        throw std::runtime_error("failed to create linux-drm-syncobj manager");
      }
      kLog.info("explicit synchronization enabled");
    }

    m_allocator = createAllocator(m_backend, m_renderer);
    if (m_allocator == nullptr) {
      throw std::runtime_error("failed to create wlr_allocator");
    }
    if (!m_backendManager->verifyOpenDevices("after allocator creation")) {
      throw std::runtime_error("renderer or allocator opened an excluded GPU");
    }

    m_effectSelections.resolveCursor();
    m_effects.prepare(m_renderer);
    m_compositor = wlr_compositor_create(m_display, 6, m_renderer);
    if (explicitSync) {
      // First, so later surface hooks see the commit without its sync points.
      m_syncobjBufferlessCommit = std::make_unique<SyncobjBufferlessCommit>(m_compositor);
    }
    m_dmabufImplicitBarrier = std::make_unique<DmabufImplicitBarrier>(m_compositor);
    if (explicitSync) {
      m_syncobjAcquireBarrier = std::make_unique<SyncobjAcquireBarrier>(m_compositor);
      m_syncobjUnmapRelease = std::make_unique<SyncobjUnmapRelease>(m_compositor);
      m_syncobjSupersededRelease = std::make_unique<SyncobjSupersededRelease>(m_compositor);
    }
    wlr_subcompositor_create(m_display);
    wlr_data_device_manager_create(m_display);
    if (wlr_primary_selection_v1_device_manager_create(m_display) == nullptr) {
      throw std::runtime_error("failed to create primary-selection manager");
    }
    m_securityContextManager = wlr_security_context_manager_v1_create(m_display);
    if (m_securityContextManager == nullptr) {
      throw std::runtime_error("failed to create security-context manager");
    }
    wl_display_set_global_filter(m_display, filterGlobal, this);
    m_drmLeaseManager = std::make_unique<DrmLeaseManager>(m_display, m_backend);
    updateDrmLeaseState();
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

    m_outputs.createLayout();
    // A scene helper served by libwlroots allocates nodes too small for
    // umbrielfx's trailing fields, which renders every surface black instead of
    // failing. Refuse to build a scene on top of that.
    if (const char* mismatch = umbrielfx_scene_check_helpers(); mismatch != nullptr) {
      throw std::runtime_error(std::string("umbrielfx scene helpers are not linked correctly: ") + mismatch);
    }
    m_scene = wlr_scene_create();
    if (linuxDmabuf != nullptr) {
      wlr_scene_set_linux_dmabuf_v1(m_scene, linuxDmabuf);
    }
    if (!m_surfaceColors.registerScene(m_scene)) {
      throw std::runtime_error("failed to register the scene's surface color resolver");
    }
    m_colorManager = std::make_unique<ColorManager>(m_display, m_renderer, m_surfaceColors, m_desktopOutputs);
    if (m_renderer->features.input_color_transform && !m_colorManager->advertised()) {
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
    m_sceneLayout = wlr_scene_attach_output_layout(m_scene, m_desktopOutputs.layout());
    wlr_scene_set_background_color(m_scene, config().colors.backdrop.data());

    m_backdrop = wlr_scene_rect_create(&m_scene->tree, 0, 0, config().colors.backdrop.data());
    wlr_scene_rect_set_corner_radius(m_backdrop, 0);
    m_sceneRoots = std::make_unique<SceneRoots>(m_scene);
    wlr_scene_node_lower_to_bottom(&m_backdrop->node);
    m_insertHint = std::make_unique<HintRect>(m_animations, m_sceneRoots->tree(SceneRoot::Drag));
    m_scratchpadManager.emplace(*this, m_sceneRoots->tree(SceneRoot::Scratchpads));
    m_hitTest.emplace(m_scene, m_sessionState, m_desktopOutputs, *m_scratchpadManager, m_pointerHold);
    const Desktop desktop{
        .views = m_registry,
        .layers = m_layers,
        .workspaces = m_workspaceInventory,
        .scratchpads = m_scratchpadManager.ref(),
        .overview = m_overview.ref(),
    };
    m_focus.emplace(
        SessionContext{.state = m_sessionState, .seat = m_seatFocus, .events = m_stateEvents}, m_desktopOutputs,
        desktop, wl_display_get_event_loop(m_display),
        FocusManager::PointerHooks{
            .cancelSceneRefocus = [this] { m_cursor->cancelSceneRefocus(); },
            .invalidateHover = [this] { m_cursor->invalidateHoverFocus(); },
            .releaseRuleConfinement = [this](View& view) { m_cursor->releaseRuleConfinement(view); },
            .clearFocusOverridingGrab = [this] { m_cursor->clearPointerFocusOverridingGrab(); },
            .hoverTarget = [this] { return m_cursor->hoverRaiseTarget(); },
        }
    );
    m_displacement = std::make_unique<WorkspaceDisplacement>(
        wl_display_get_event_loop(m_display), m_desktopOutputs, m_registry, m_workspaceInventory, *m_scratchpadManager,
        WorkspaceDisplacement::Hooks{
            .refreshSurfaceScales = [this] { m_outputs.refreshSurfaceScales(); },
            .refocus = [this] { m_focus->refocus(); },
            .windowsChanged = [this] { m_stateEvents.changed(StateEvent::Windows); },
        }
    );
    m_overlays = std::make_unique<Overlays>(*this, m_sceneRoots->tree(SceneRoot::Overlays));
    m_permissions = std::make_unique<Permissions>(*this);
    m_pointers = std::make_unique<PointerDevices>(*this);
    m_switches = std::make_unique<Switches>(*this);
    m_touchDevices = std::make_unique<TouchDevices>(*this);
    m_effects.syncLightLayer();

    m_gammaManager = wlr_gamma_control_manager_v1_create(m_display);
    m_setGamma.notify = onSetGamma;
    wl_signal_add(&m_gammaManager->events.set_gamma, &m_setGamma);

    // Version 6 adds the suspended state hidden tabs are given. The window-manager capabilities version 5 sends default
    // to every capability, which is what a client assumed before, so no client sees a change in what it may ask for.
    m_xdgShell = wlr_xdg_shell_create(m_display, 6);
    m_newXdgToplevel.notify = onNewXdgToplevel;
    wl_signal_add(&m_xdgShell->events.new_toplevel, &m_newXdgToplevel);
    m_newXdgPopup.notify = onNewXdgPopup;
    wl_signal_add(&m_xdgShell->events.new_popup, &m_newXdgPopup);

    wlr_xdg_foreign_registry* foreignRegistry = wlr_xdg_foreign_registry_create(m_display);
    if (foreignRegistry == nullptr) {
      throw std::runtime_error("failed to create xdg-foreign registry");
    }
    if (wlr_xdg_foreign_v2_create(m_display, foreignRegistry) == nullptr) {
      throw std::runtime_error("failed to create xdg-foreign global");
    }
    wlr_xdg_wm_dialog_v1* dialogManager = wlr_xdg_wm_dialog_v1_create(m_display, 1);
    if (dialogManager == nullptr) {
      throw std::runtime_error("failed to create xdg-dialog global");
    }
    m_newXdgDialog.notify = onNewXdgDialog;
    wl_signal_add(&dialogManager->events.new_dialog, &m_newXdgDialog);

    m_xdgToplevelTagManager = wlr_xdg_toplevel_tag_manager_v1_create(m_display, 1);
    if (m_xdgToplevelTagManager == nullptr) {
      throw std::runtime_error("failed to create XDG toplevel tag manager");
    }
    m_setXdgToplevelTag.notify = onSetXdgToplevelTag;
    wl_signal_add(&m_xdgToplevelTagManager->events.set_tag, &m_setXdgToplevelTag);

    m_xdgToplevelIconManager = wlr_xdg_toplevel_icon_manager_v1_create(m_display, 1);
    if (m_xdgToplevelIconManager == nullptr) {
      throw std::runtime_error("failed to create XDG toplevel icon manager");
    }
    std::array<int, 8> preferredIconSizes = {16, 24, 32, 48, 64, 96, 128, 256};
    wlr_xdg_toplevel_icon_manager_v1_set_sizes(
        m_xdgToplevelIconManager, preferredIconSizes.data(), preferredIconSizes.size()
    );
    m_setXdgToplevelIcon.notify = onSetXdgToplevelIcon;
    wl_signal_add(&m_xdgToplevelIconManager->events.set_icon, &m_setXdgToplevelIcon);

    m_xdgDecorationManager = wlr_xdg_decoration_manager_v1_create(m_display);
    m_newXdgDecoration.notify = onNewXdgDecoration;
    wl_signal_add(&m_xdgDecorationManager->events.new_toplevel_decoration, &m_newXdgDecoration);

    m_serverDecorationManager = wlr_server_decoration_manager_create(m_display);
    m_newLegacyDecoration.notify = onNewLegacyDecoration;
    wl_signal_add(&m_serverDecorationManager->events.new_decoration, &m_newLegacyDecoration);
    wlr_server_decoration_manager_set_default_mode(
        m_serverDecorationManager, WLR_SERVER_DECORATION_MANAGER_MODE_SERVER
    );

    m_layerShell = wlr_layer_shell_v1_create(m_display, 4);
    m_newLayerSurface.notify = onNewLayerSurface;
    wl_signal_add(&m_layerShell->events.new_surface, &m_newLayerSurface);

    m_foreignToplevelManager = wlr_foreign_toplevel_manager_v1_create(m_display);
    m_extForeignToplevelList = wlr_ext_foreign_toplevel_list_v1_create(m_display, 1);

    m_workspaceManager = wlr_ext_workspace_manager_v1_create(m_display, 1);
    m_workspaceCommit.notify = onWorkspaceCommit;
    wl_signal_add(&m_workspaceManager->events.commit, &m_workspaceCommit);

    wlr_session_lock_manager_v1* lockManager = wlr_session_lock_manager_v1_create(m_display);
    m_lock.connect(lockManager);

    m_relativePointerManager = wlr_relative_pointer_manager_v1_create(m_display);
    m_pointerConstraints = wlr_pointer_constraints_v1_create(m_display);
    m_newPointerConstraint.notify = onNewPointerConstraint;
    wl_signal_add(&m_pointerConstraints->events.new_constraint, &m_newPointerConstraint);
    m_pointerWarpProtocol = std::make_unique<PointerWarpProtocol>(*this);
    m_pointerGestures = wlr_pointer_gestures_v1_create(m_display);
    m_virtualKeyboardManager = wlr_virtual_keyboard_manager_v1_create(m_display);
    m_newVirtualKeyboard.notify = onNewVirtualKeyboard;
    wl_signal_add(&m_virtualKeyboardManager->events.new_virtual_keyboard, &m_newVirtualKeyboard);
    m_virtualPointerManager = wlr_virtual_pointer_manager_v1_create(m_display);
    m_newVirtualPointer.notify = onNewVirtualPointer;
    wl_signal_add(&m_virtualPointerManager->events.new_virtual_pointer, &m_newVirtualPointer);
    m_tabletManager = wlr_tablet_v2_create(m_display);

    m_idleNotifier = wlr_idle_notifier_v1_create(m_display);
    m_idleInhibitManager = wlr_idle_inhibit_v1_create(m_display);
    m_newIdleInhibitor.notify = onNewIdleInhibitor;
    wl_signal_add(&m_idleInhibitManager->events.new_inhibitor, &m_newIdleInhibitor);
    if (!m_shortcutsInhibitors.connect(m_display)) {
      throw std::runtime_error("failed to create keyboard-shortcuts-inhibit manager");
    }

    wlr_screencopy_manager_v1_create(m_display);
    wlr_ext_output_image_capture_source_manager_v1_create(m_display, 1);
    m_captureSessions.start();
    m_captureScaleProtocol = std::make_unique<CaptureScaleProtocol>(*this);
    m_outputRegionCaptureProtocol = std::make_unique<OutputRegionCaptureProtocol>(*this);
    m_toplevelIconProtocol = std::make_unique<ToplevelIconProtocol>(m_display);

    m_outputs.connectManager();

    m_activation = std::make_unique<Activation>(*this, m_display);
    m_launcher.emplace(*m_activation, [this] { return m_xwayland != nullptr ? m_xwayland->displayName() : nullptr; });

    m_cursor = std::make_unique<Cursor>(*this);
    m_desktopOutputs.setPointer(m_cursor->wlr());
    createScreenshots();
    m_outputs.watchLayout();
    m_seat = std::make_unique<Seat>(*this);
    m_tabletDevices = std::make_unique<TabletDevices>(*this);
    m_inputMethodRelay = std::make_unique<InputMethodRelay>(*this);
    m_keyboards = std::make_unique<Keyboards>(*this);
    m_seatFocus.attach(
        m_seat->wlr(),
        {
            .enter = [this](wlr_surface* surface, SeatFocus::Grab grab) { m_keyboards->enterFocus(surface, grab); },
            .clear = [this] { m_keyboards->clearFocus(); },
        }
    );
    m_gestures = std::make_unique<Gestures>(*this);
    m_overview.emplace(*this);
    m_targets = std::make_unique<ActionTargets>(desktop, *m_focus, m_desktopOutputs, *m_cursor->wlr());
    m_navigation = std::make_unique<Navigation>(desktop, *m_focus, *m_cursor, m_desktopOutputs);
    m_configReload = std::make_unique<ConfigReload>(
        desktop, *m_focus, m_outputs,
        ConfigReload::Input{
            .keyboards = *m_keyboards,
            .pointers = *m_pointers,
            .tablets = *m_tabletDevices,
            .touch = *m_touchDevices,
            .seat = *m_seat,
            .cursor = *m_cursor,
            .gestures = *m_gestures,
            .bindings = m_bindings,
        },
        ConfigReload::Rendering{
            .scene = m_scene,
            .renderer = [this] { return m_renderer; },
            .effects = m_effects,
            .selections = m_effectSelections,
            .backgroundEffect = *m_backgroundEffect,
        },
        configReloadHooks()
    );
    // Focus drives both the advertised layer list and pointer constraints. Register after the components those
    // handlers touch so an early focus event cannot observe a half-built server.
    m_keyboardFocusChange.notify = onKeyboardFocusChange;
    wl_signal_add(&m_seat->wlr()->keyboard_state.events.focus_change, &m_keyboardFocusChange);
    updateSeatCapabilities();

    m_newOutput.notify = onNewOutput;
    wl_signal_add(&m_backend->events.new_output, &m_newOutput);
    m_newInput.notify = onNewInput;
    wl_signal_add(&m_backend->events.new_input, &m_newInput);

    wlr_log(WLR_INFO, "mod key: %s (%s session)", m_nested ? "Alt" : "Super", m_nested ? "nested" : "native");
    kLog.info("mod key: {} ({} session)", m_nested ? "Alt" : "Super", m_nested ? "nested" : "native");
  }

  void Server::createScreenshots() {
    const auto scope = [this] { return screenshotScope(m_sessionState, m_lock.session(), m_session); };
    m_screenshotSelection = std::make_unique<ScreenshotSelection>(
        m_sceneRoots->tree(SceneRoot::Overlays), *m_cursor->wlr(),
        ScreenshotSelection::Hooks{
            .input =
                [this, scope] {
                  return scope() == ScreenshotScope::Desktop ? m_cursor->selectionInput() : SelectionInput::Blocked;
                },
            .modifiers = [this] { return m_bindings.modifiers(); },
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
            .renderer = [this] { return m_renderer; },
            .focusedWindow = [this] { return m_focus->window(); },
            .pipe = [this](
                        const std::string& command, int image
                    ) { m_launcher->spawn({.command = command.c_str(), .activationToken = true, .stdinFd = image}); },
            .copy = [this](int image) { setClipboardImage(m_seat->wlr(), m_display, image); },
            .admits = [this](
                          const wl_client* client
                      ) { return ScreenshotProtocol::admits(client, clientSecurityContext(client)); },
        }
    );
  }

  Server::~Server() {
    m_runtime.clearEnvironment();
    m_lock.stopGreeter();
    m_screenshots->cancel();
    m_sessionState.stop();
    updateDrmLeaseState();
    if (m_globalShortcuts != nullptr) {
      m_globalShortcuts.reset();
      wl_display_flush_clients(m_display);
    }
    m_inputCapture.reset();
    m_captureScaleProtocol.reset();
    m_outputRegionCaptureProtocol.reset();
    m_pointerWarpProtocol.reset();
    if (m_sessionActive.link.next != nullptr) {
      wl_list_remove(&m_sessionActive.link);
    }
    if (m_cursor != nullptr) {
      m_cursor->grab().finishToplevelDrag(false);
    }
    m_runtime.stopWatchingExit();
    if (m_rendererRecoveryIdle != nullptr) {
      wl_event_source_remove(m_rendererRecoveryIdle);
      m_rendererRecoveryIdle = nullptr;
    }
    m_clientFrames.stop();
    if (m_protocolLogger != nullptr) {
      wl_protocol_logger_destroy(m_protocolLogger);
      m_protocolLogger = nullptr;
    }
    wl_list_remove(&m_clientCreated.link);
    wl_list_remove(&m_newOutput.link);
    wl_list_remove(&m_newInput.link);
    wl_list_remove(&m_newXdgToplevel.link);
    wl_list_remove(&m_setXdgToplevelIcon.link);
    wl_list_remove(&m_setXdgToplevelTag.link);
    wl_list_remove(&m_newXdgDialog.link);
    wl_list_remove(&m_newXdgPopup.link);
    wl_list_remove(&m_newXdgDecoration.link);
    wl_list_remove(&m_newLegacyDecoration.link);
    wl_list_remove(&m_newLayerSurface.link);
    m_lock.disconnect();
    wl_list_remove(&m_newPointerConstraint.link);
    wl_list_remove(&m_newVirtualKeyboard.link);
    wl_list_remove(&m_newVirtualPointer.link);
    wl_list_remove(&m_newIdleInhibitor.link);
    m_shortcutsInhibitors.disconnect();
    m_captureSessions.disconnect();
    m_activation.reset();
    wl_list_remove(&m_workspaceCommit.link);
    wl_list_remove(&m_setGamma.link);
    m_outputs.disconnect();
    wl_list_remove(&m_rendererLost.link);
    wl_list_remove(&m_keyboardFocusChange.link);
    // Scratchpad workspaces reference their output's group and their windows; park them while both still exist.
    if (m_scratchpadManager.alive()) {
      for (const auto& output : m_outputs.all()) {
        m_scratchpadManager->releaseOutput(output.get());
      }
    }
    m_configWatcher.reset();
    m_stateEvents.setListener({});
    m_ipc.reset();
    m_insertHint.reset();
    // Each snapshot destroys its own scene tree.
    m_closeSnapshots.clear();
    m_overview.reset();
    m_lock.clear();
    m_layers.clear();
    m_focus->cancelHoverRaise();
    m_registry.clear();
    // After the views, which hold listeners on X11 surfaces, and before the seat, which unmanaged X11 windows release
    // keyboard focus through. The Xwayland client itself goes with the other Wayland clients below.
    m_xwayland.reset();
    m_eisInput.reset();
    m_keyboards.reset();
    m_shortcutsInhibitors.clearManual();
    // The backend destroys physical input devices below, after the seat and cursor; detach their watchers first.
    m_pointers.reset();
    m_touchDevices.reset();
    m_tabletDevices.reset();
    m_switches.reset();
    m_outputs.clear();
    m_workspaceInventory.clearParked();
    m_inputMethodRelay.reset();
    m_seatFocus.detach();
    m_seat.reset();
    // Holds listeners on the wlr_cursor's gesture signals. wlr_cursor_destroy
    // asserts its signal lists are empty, so this must precede the cursor.
    m_gestures.reset();
    m_desktopOutputs.setPointer(nullptr);
    m_cursor.reset();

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
    m_toplevelIconProtocol.reset();
    m_drmLeaseManager.reset();
    m_colorManager.reset();
    m_dmabufImplicitBarrier.reset();
    m_backgroundEffect.reset();
    m_shellMaterial.reset();
    m_syncobjAcquireBarrier.reset();
    m_syncobjUnmapRelease.reset();
    m_syncobjSupersededRelease.reset();
    m_syncobjBufferlessCommit.reset();
    // Ipc and portal teardown above can still report screen cast and approval changes.
    m_permissions.reset();
    // Chrome components destroy scene nodes in their destructors, so they must go before the scene tree does; otherwise
    // the destructor body frees the nodes and the member destructors touch already-freed memory.
    m_overlays.reset();
    m_displacement.reset();
    m_scratchpadManager.reset();
    wlr_scene_node_destroy(&m_scene->tree.node);
    m_displayGpuAllocators.destroyAll();
    wlr_allocator_destroy(m_allocator);
    m_effects.clear();
    wlr_renderer_destroy(m_renderer);
    m_backendManager.reset();
    m_backend = nullptr;
    m_session = nullptr;
    wl_display_destroy(m_display);
  }

  bool Server::surfaceTreeTearingAsync(wlr_surface* surface) const {
    if (surface == nullptr || m_tearingControlManager == nullptr) {
      return false;
    }
    struct Context {
      wlr_tearing_control_manager_v1* manager;
      bool async = false;
    } context{.manager = m_tearingControlManager};
    // Clients such as Wine present from a subsurface and set the hint there.
    wlr_surface_for_each_surface(
        surface,
        [](wlr_surface* candidate, int, int, void* data) {
          auto* context = static_cast<Context*>(data);
          context->async = context->async
              || wlr_tearing_control_manager_v1_surface_hint_from_surface(context->manager, candidate)
                  == WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC;
        },
        &context
    );
    return context.async;
  }

  bool Server::startGreeter(const char* executable) {
    m_sessionState.setLogin();
    m_outputs.setGreeterLayout(readGreeterLayout(std::getenv("UMBRIEL_GREETER_OUTPUTS")));
    unsetenv("UMBRIEL_GREETER_OUTPUTS");
    wl_display_set_global_filter(
        m_display,
        [](const wl_client*, const wl_global* global, void*) {
          const std::string_view name = wl_global_get_interface(global)->name;
          return name == "ext_session_lock_manager_v1"
              || name == "zxdg_output_manager_v1"
              || isAllowedSecurityContextGlobal(name);
        },
        nullptr
    );
    if (!startBackend()) {
      return false;
    }
    m_sessionState.started();
    return m_lock.startLogin(executable);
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
    if (m_outputs.greeterLayout()) {
      m_outputs.finishGreeterLayout();
    }
    if (m_runtime.handoff().connected()
        && (!m_session->active || std::ranges::none_of(m_outputs.all(), [](const auto& output) {
             return output->wlr() && output->wlr()->enabled;
           }))) {
      kLog.error("no active output for login handoff");
      return false;
    }
    m_runtime.handoff().ready();
    if (m_session != nullptr) {
      m_sessionState.setActive(m_session->active);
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
    for (const auto& output : m_outputs.all()) {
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

    m_clientFrames.start();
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

    m_inputCapture = std::make_unique<InputCapture>(*this);
    m_inputCapture->setAuthorize([this](uint64_t id, std::string_view name, uint32_t persistMode) {
      m_permissions->requestInputCapture(id, name, persistMode);
    });
    m_inputCapture->setAuthorizationCancelled([this](uint64_t id) { m_permissions->cancelInputCapture(id); });
    m_inputCapture->setActiveChanged([this](bool active) { inputCaptureStateChanged(active); });
    m_globalShortcuts = std::make_unique<GlobalShortcuts>(*this);
    m_globalShortcuts->setAuthorize([this](auto id, auto application, const auto& bind) {
      m_permissions->requestGlobalShortcuts(id, application, bind);
    });
    m_globalShortcuts->setAuthorizationCancelled([this](auto id) { m_permissions->cancelGlobalShortcuts(id); });
    for (const auto& keyboard : m_keyboards->all()) {
      for (size_t index = 0; index < keyboard->wlr()->num_keycodes; ++index) {
        m_globalShortcuts->observeKey(keyboard.get(), keyboard->wlr()->keycodes[index], 0, true);
      }
      if (!keyboard->virtualDevice()) {
        m_inputCapture->addKeyboard(keyboard->wlr());
      }
    }

    // Create the Xwayland server before session services and autostart so X11
    // applications can connect. It starts lazily: the X display socket exists
    // now, and Xwayland itself spawns when the first X client connects.
    if (config().general.xwayland) {
      m_eisInput = std::make_unique<EisInput>(*this);
      m_eisInput->setAuthenticate([this](pid_t peer) {
        return m_xwayland != nullptr && m_xwayland->authenticateInputPeer(peer);
      });
      m_eisInput->setAuthorize([this](uint64_t id, std::string_view name) {
        m_permissions->requestInputEmulation(id, name);
      });
      m_eisInput->setAuthorizationCancelled([this](uint64_t id) { m_permissions->cancelInputEmulation(id); });
      m_xwayland = std::make_unique<Xwayland>(
          m_display, m_compositor,
          SceneContext{
              .outputs = m_desktopOutputs,
              .roots = *m_sceneRoots,
              .clock = m_animations,
              .effects = m_effects,
              .closeSnapshots = m_closeSnapshots,
          },
          SessionContext{.state = m_sessionState, .seat = m_seatFocus, .events = m_stateEvents}, m_layers,
          Xwayland::Hooks{
              .windowAnnounced = [this](
                                     Xwayland& owner, wlr_xwayland_surface* surface
                                 ) { return std::make_unique<XwaylandWindow>(*this, owner, surface); },
              .captureBlocked = [this](const wlr_xwayland_surface* surface) -> std::optional<bool> {
                const auto view = std::ranges::find_if(m_registry.all(), [surface](const auto& entry) {
                  return entry->xwaylandSurface() == surface;
                });
                return view != m_registry.all().end() ? std::optional((*view)->captureBlocked()) : std::nullopt;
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
      m_xwayland->applyCursor(m_cursor->xcursorManager());
      if (m_xwayland->available() && m_xwayland->setInputSocket(m_eisInput->socketFd())) {
        setenv("DISPLAY", m_xwayland->displayName(), 1);
      } else {
        // A creation failure already logged itself in the Xwayland constructor; only this branch is otherwise silent.
        if (m_xwayland->available()) {
          kLog.error("Xwayland could not expose its EIS input socket; X11 applications will not work");
        }
        m_xwayland.reset();
        m_eisInput.reset();
      }
    }

    // Wait before applying configured values locally, so the importer keeps
    // the inherited PATH and bus addresses. Readiness and autostart must not
    // release session services until these imports have completed.
    if (!m_nested && !m_runtime.publishEnvironment()) {
      return false;
    }
    if (!m_nested && m_session != nullptr && m_backendManager->native()) {
      m_lock.createHint(loop);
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
    m_overlays->start(config().general.showCheatsheet);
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
        .cancelPreview =
            [this] {
              if (m_ipc != nullptr) {
                m_ipc->outputPreview().cancel();
              }
            },
        .shortcutsChanged =
            [this] {
              if (m_globalShortcuts != nullptr) {
                m_globalShortcuts->refreshConfig();
              }
            },
        .generalChanged =
            [this] {
              if (m_xwayland != nullptr) {
                m_xwayland->updatePrimaryOutput();
              }
            },
        .themeChanged =
            [this] {
              if (m_ipc != nullptr) {
                m_ipc->events().changed(IpcEvent::Theme);
              }
            },
        .backdropChanged =
            [this] {
              markDirty(Dirty::Backdrop);
              if (m_sessionState.hidden()) {
                m_lock.updateBlank();
              }
            },
        .chromeStale = [this](Dirty what) { markDirty(what); },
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
    if (config().general.xwayland && m_xwayland == nullptr) {
      // Derived from runtime state rather than recorded while reading the configuration, so it is re-drawn on every
      // reload; the failure itself is logged once, where it happens.
      ConfigDiagnostic diagnostic;
      diagnostic.severity = ConfigDiagnostic::Severity::Warning;
      diagnostic.message =
          "general.xwayland is enabled, but the Xwayland server could not be created; X11 applications will not work";
      diagnostics.push_back(std::move(diagnostic));
    }
    m_overlays->showDiagnostics(diagnostics);
  }

  void Server::markDirty(Dirty what) {
    m_dirty |= what;
    // Recording is only useful if a frame follows, so ask for one. Marking work
    // that nothing then flushes would simply never happen.
    for (const auto& output : m_outputs.all()) {
      if (output->wlr() != nullptr) {
        wlr_output_schedule_frame(output->wlr());
      }
    }
  }

  void Server::flushChrome(Dirty fromOutput) {
    const Dirty pending = fromOutput | std::exchange(m_dirty, Dirty::None);
    if (has(pending, Dirty::Banner)) {
      m_overlays->relayoutBanner();
    }
    if (has(pending, Dirty::Backdrop)) {
      updateBackdrop();
    }
    if (has(pending, Dirty::Cheatsheet)) {
      m_overlays->relayoutCheatsheet();
    }
    if (has(pending, Dirty::QuitConfirm)) {
      m_overlays->relayoutConfirmation();
    }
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
      for (const auto& output : m_outputs.all()) {
        if (!output->advanceHandoff()) {
          complete = false;
        }
      }
      const auto remaining =
          std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
      if (complete
          || remaining.count() <= 0
          || wl_event_loop_dispatch(wl_display_get_event_loop(m_display), static_cast<int>(remaining.count())) < 0) {
        for (const auto& output : m_outputs.all()) {
          output->finishHandoff();
        }
        m_runtime.handoff().retire(wl_display_get_event_loop(m_display));
        break;
      }
    }
  }

  void Server::stop() {
    m_sessionState.stop();
    m_lock.stopGreeter();
    m_permissions->failGlobalShortcuts();
    if (m_globalShortcuts != nullptr) {
      m_globalShortcuts->suspend();
      wl_display_flush_clients(m_display);
    }
    updateDrmLeaseState();
    wl_display_terminate(m_display);
  }

  uint32_t Server::modKey() const { return config().general.modMask(); }

  std::string_view Server::modKeyName() const {
    if (!config().general.modKey) {
      return m_nested ? "Alt" : "Super";
    }
    switch (*config().general.modKey) {
    case ModifierKey::Super:
      return "Super";
    case ModifierKey::Alt:
      return "Alt";
    case ModifierKey::Control:
      return "Ctrl";
    case ModifierKey::Shift:
      return "Shift";
    }
    return "Super";
  }

  void Server::setEffectLightLayer(bool present) {
    // Effects can ask before the scene exists.
    if (m_sceneRoots != nullptr) {
      m_sceneRoots->setEffectLight(present);
    }
  }

  void Server::addEmulatedKeyboard(wlr_input_device* device) {
    m_keyboards->add(device);
    updateSeatCapabilities();
  }

  void Server::addEmulatedPointer(wlr_input_device* device) { m_pointers->add(device); }

  void Server::updateSeatCapabilities() { m_seat->updateCapabilities(!m_keyboards->empty(), !m_touchDevices->empty()); }

  bool Server::settled() const {
    if (m_animations.active()) {
      return false;
    }
    // A window whose latest configure is still queued, or not yet acknowledged and committed, has not drawn the state
    // the compositor asked for.
    for (const auto& view : m_registry.all()) {
      if (view->effectSelectionPending()) {
        return false;
      }
      if (view->mapped() && view->configureOutstanding()) {
        return false;
      }
    }
    for (const DesktopOutput* output : m_desktopOutputs.all()) {
      const WorkspaceGroup* group = m_workspaceInventory.groupOn(output);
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
        || std::ranges::none_of(m_scratchpadManager->workspaces(), [](const Workspace* workspace) {
             return workspace->arrangePending();
           });
  }

} // namespace umbriel
