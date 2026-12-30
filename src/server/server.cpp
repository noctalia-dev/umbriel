#include "server/server.h"

#include "config/config.h"
#include "config/config_diag.h"
#include "config/config_watcher.h"
#include "config/resolve.h"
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
#include "lock/locked_hint.h"
#include "lock/session_lock.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/effect_registry.h"
#include "scene/hint_rect.h"
#include "scene/update_batch.h"
#include "server/activation.h"
#include "server/allocator.h"
#include "server/backend_manager.h"
#include "server/background_effect.h"
#include "server/capture_scale_protocol.h"
#include "server/color_manager.h"
#include "server/dmabuf_implicit_barrier.h"
#include "server/drm_lease.h"
#include "server/ipc.h"
#include "server/keyboards.h"
#include "server/output_region_capture_protocol.h"
#include "server/overlays.h"
#include "server/permissions.h"
#include "server/pointer_devices.h"
#include "server/pointer_warp_protocol.h"
#include "server/shell_material.h"
#include "server/switches.h"
#include "server/syncobj_acquire_barrier.h"
#include "server/syncobj_bufferless_commit.h"
#include "server/syncobj_superseded_release.h"
#include "server/syncobj_unmap_release.h"
#include "server/tablet_devices.h"
#include "server/toplevel_icon_protocol.h"
#include "server/touch_devices.h"
#include "umbriel_session_services.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_displacement.h"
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
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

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
          policy->advertiseScreenshots = ScreenshotProtocol::visible(*server, client);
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

    std::string shellQuote(std::string_view value) {
      std::string quoted("'");
      for (const char character : value) {
        if (character == '\'') {
          quoted += "'\\''";
        } else {
          quoted += character;
        }
      }
      quoted += '\'';
      return quoted;
    }

    void applyConfiguredEnvironment() {
      for (const auto& [name, value] : config().environment.variables) {
        if (setenv(name.c_str(), value.c_str(), 1) != 0) {
          kLog.warn("failed to export environment variable {}", name);
        }
      }
    }

    const std::string kSessionVariables =
        "WAYLAND_DISPLAY DISPLAY XDG_CURRENT_DESKTOP XDG_SESSION_DESKTOP XDG_SESSION_TYPE "
        "XCURSOR_THEME XCURSOR_SIZE UMBRIEL_SOCKET";

    std::string activationCommand(const std::string& arguments) {
      // Autolaunch over X11 would block on Xwayland while the event loop is stopped.
      return "if [ -z \"${DBUS_SESSION_BUS_ADDRESS:-}\" ] && [ -S \"${XDG_RUNTIME_DIR:-}/bus\" ]; then "
             "export DBUS_SESSION_BUS_ADDRESS=\"unix:path=$XDG_RUNTIME_DIR/bus\"; fi; "
             "if [ -n \"${DBUS_SESSION_BUS_ADDRESS:-}\" ] "
             "&& command -v dbus-update-activation-environment >/dev/null 2>&1; then "
             "dbus-update-activation-environment"
          + arguments
          + " || { echo 'umbriel: failed to update the D-Bus activation environment' >&2; exit 1; }; fi; ";
    }

    bool activationSetting(std::string_view name) {
      // The login session owns the bus and service manager connections.
      return !std::ranges::contains(kSystemdControlEnvironmentVariables, name)
          && name != "DBUS_SYSTEM_BUS_ADDRESS"
          && name != "DINIT_SOCKET_PATH";
    }

    std::string graphicalActivationArguments(bool desktop, bool clear) {
      std::string arguments;
      std::istringstream names(kSessionVariables);
      for (std::string name; names >> name;) {
        // Explicit cursor settings take precedence. Send each name only once, including at logout.
        if (desktop && std::ranges::contains(config().environment.variables | std::views::keys, name)) {
          continue;
        }
        arguments += ' ' + name;
        if (clear) {
          arguments += '=';
        }
      }
      return arguments;
    }

    std::function<bool()> activationCleanup(bool desktop) {
      std::string arguments = graphicalActivationArguments(desktop, true);
      // Keep the original importer environment across configuration reloads. The
      // activation API can only replace values, so clear previously absent ones.
      std::vector<EnvironmentEntry> original;
      for (const auto& [name, value] : config().environment.variables) {
        const char* previous = std::getenv(name.c_str());
        original.emplace_back(name, previous ? std::optional<std::string>(previous) : std::nullopt);
        if (desktop && activationSetting(name)) {
          arguments += " " + name + (previous ? "" : "=");
        }
      }
      return [command = activationCommand(arguments), original = std::move(original)] {
        return runShellCommand(command, original);
      };
    }

    std::string sessionEnvironmentCommand(bool managedReadiness, const std::string& dinitControl, bool desktop) {
      std::string configuredAssignments;
      std::string activation = graphicalActivationArguments(desktop, false);
      for (const auto& [name, value] : config().environment.variables) {
        const auto assignment = ' ' + shellQuote(std::format("{}={}", name, value));
        configuredAssignments += assignment;
        if (desktop && activationSetting(name)) {
          activation += assignment;
        }
      }

      const std::string publishConfigured =
          configuredAssignments.empty() ? "" : " && systemctl --user set-environment" + configuredAssignments;
      // A direct launch cannot start packaged systemd services when they were omitted at build time.
      const bool publishSystemd = UMBRIEL_SYSTEMD_SESSION_SERVICES != 0 || managedReadiness;
      std::string command = "variables='" + kSessionVariables + "'; ";
      if (!dinitControl.empty()) {
        std::string assignments;
        std::istringstream names(kSessionVariables);
        for (std::string name; names >> name;) {
          if (const char* value = std::getenv(name.c_str()); value != nullptr) {
            assignments += ' ' + shellQuote(name + '=' + value);
          }
        }
        command += dinitControl
            + " unsetenv $variables && "
            + dinitControl
            + " setenv"
            + assignments
            + configuredAssignments
            + " || { echo 'umbriel: failed to publish the session environment' >&2; exit 1; }; ";
      } else if (publishSystemd) {
        command += "systemd_ready=false; "
                   "if command -v systemctl >/dev/null 2>&1 && systemctl --user show-environment >/dev/null 2>&1; then "
                   "if systemctl --user import-environment $variables";
        command += publishConfigured;
        command += "; then systemd_ready=true; else "
                   "echo 'umbriel: failed to publish the session environment' >&2; exit 1; fi; fi; ";
      }
      command += activationCommand(activation);
      if (!dinitControl.empty() || !publishSystemd) {
        return command;
      }
      if (managedReadiness) {
        command += "$systemd_ready";
      } else {
        command += "if $systemd_ready; then systemctl --user start --no-block umbriel-session.target; fi";
      }
      return command;
    }

  } // namespace

  void Server::inputCaptureStateChanged(bool active) {
    if (m_stopping) {
      return;
    }
    if (active && m_globalShortcuts != nullptr) {
      m_permissions->failGlobalShortcuts();
      m_globalShortcuts->suspend();
    }
    const uint32_t capabilities = active ? m_inputCapture->capabilities() : m_inputCaptureCapabilities;
    m_inputCaptureCapabilities = active ? capabilities : 0;
    m_pendingReleases.clearForCapture((capabilities & 1U) != 0, (capabilities & 2U) != 0);
    if ((capabilities & 1U) != 0) {
      for (const auto& keyboard : m_keyboards->all()) {
        keyboard->prepareInputCapture(!active);
      }
      if (active) {
        m_keyboards->notifyClearFocus();
        m_seat->notifyPointerModifiers(true);
      } else if (!sessionLocked()) {
        m_focus.refocus();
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
    self->updateDrmLeaseState();
    if (!self->m_session->active) {
      self->m_screenshots.cancel();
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
      m_drmLeaseManager->setActive(
          !m_stopping && !m_sessionLocked && m_sessionLock == nullptr && (m_session == nullptr || m_session->active)
      );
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

  pid_t surfaceClientPid(const wlr_surface* surface) {
    if (surface == nullptr || surface->resource == nullptr) {
      return -1;
    }
    pid_t pid = -1;
    wl_client_get_credentials(wl_resource_get_client(surface->resource), &pid, nullptr, nullptr);
    return pid > 0 ? pid : -1;
  }

  Server::Server()
      : m_effects(*this),
        m_workspaceInventory(
            m_outputs,
            {
                .focusedOutput = [this] { return focusedOutput(); },
                .preferredOutput = [this] { return outputFromWlr(preferredOutput()); },
                .createParked =
                    [this](std::string id, const DeclaredWorkspace& declared, ResolvedLayoutConfig layout) {
                      wlr_ext_workspace_handle_v1* handle =
                          wlr_ext_workspace_handle_v1_create(m_workspaceManager, id.c_str(), 0);
                      return std::make_unique<Workspace>(
                          *this, handle, std::move(id), declared.name, std::move(layout), WorkspaceOrigin::Declared,
                          true, declared.homeOutput, declared.order
                      );
                    },
                .changed = [this] { scheduleIpcWorkspacesEvent(); },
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
      m_connectorHdrState.forgetBackend(backend);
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

    m_cursorEffectSlot.configuredSelector = config().effects.cursor;
    resolveEffectSlot(m_cursorEffectSlot, EffectKind::Cursor);
    effectRegistry().prepare(m_renderer);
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

    m_outputLayout = wlr_output_layout_create(m_display);
    wlr_xdg_output_manager_v1_create(m_display, m_outputLayout);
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
    if (m_renderer->features.input_color_transform) {
      m_colorManager = std::make_unique<ColorManager>(*this);
      if (!m_colorManager->valid()) {
        throw std::runtime_error("failed to create color-management manager");
      }
    }
    // Client-requested backdrop blur (ext_background_effect_v1). Created after
    // the compositor so ext-background-effect's surfaces can be looked up, and
    // before any client can bind it.
    const Config::Appearance::Blur& blur = config().appearance.blur;
    m_backgroundEffect = std::make_unique<BackgroundEffectManager>(m_display, config().clientBlurAvailable());
    if (m_backgroundEffect->global() == nullptr) {
      throw std::runtime_error("failed to create ext-background-effect manager");
    }
    if (!shellMaterial::init(m_display)) {
      throw std::runtime_error("failed to create shell material manager");
    }
    wlr_scene_set_blur_data(
        m_scene, blur.passes, blur.radius, static_cast<float>(blur.noise), static_cast<float>(blur.brightness),
        static_cast<float>(blur.contrast), static_cast<float>(blur.saturation)
    );
    m_sceneLayout = wlr_scene_attach_output_layout(m_scene, m_outputLayout);
    wlr_scene_set_background_color(m_scene, config().colors.backdrop.data());

    m_backdrop = wlr_scene_rect_create(&m_scene->tree, 0, 0, config().colors.backdrop.data());
    wlr_scene_rect_set_corner_radius(m_backdrop, 0);
    m_sceneRoots = std::make_unique<SceneRoots>(m_scene);
    wlr_scene_node_lower_to_bottom(&m_backdrop->node);
    m_scratchpadManager = std::make_unique<ScratchpadManager>(*this, m_sceneRoots->tree(SceneRoot::Scratchpads));
    m_displacement = std::make_unique<WorkspaceDisplacement>(
        wl_display_get_event_loop(m_display), m_outputs, m_registry, m_workspaceInventory, *m_scratchpadManager,
        WorkspaceDisplacement::Hooks{
            .preferredOutput = [this] { return outputFromWlr(preferredOutput()); },
            .refreshSurfaceScales = [this] { refreshSurfaceScales(); },
            .refocus = [this] { m_focus.refocus(); },
            .windowsChanged = [this] { scheduleIpcWindowsEvent(); },
        }
    );
    m_overlays = std::make_unique<Overlays>(*this, m_sceneRoots->tree(SceneRoot::Overlays));
    m_permissions = std::make_unique<Permissions>(*this);
    m_pointers = std::make_unique<PointerDevices>(*this);
    m_switches = std::make_unique<Switches>(*this);
    m_touchDevices = std::make_unique<TouchDevices>(*this);
    m_lockBlank = wlr_scene_rect_create(m_sceneRoots->tree(SceneRoot::Lock), 0, 0, config().colors.backdrop.data());
    wlr_scene_rect_set_corner_radius(m_lockBlank, 0);
    wlr_scene_node_set_enabled(&m_lockBlank->node, false);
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
    m_toplevelCaptureSourceManager = wlr_ext_foreign_toplevel_image_capture_source_manager_v1_create(m_display, 1);
    m_toplevelCaptureRequest.notify = onToplevelCaptureRequest;
    wl_signal_add(&m_toplevelCaptureSourceManager->events.new_request, &m_toplevelCaptureRequest);

    m_workspaceManager = wlr_ext_workspace_manager_v1_create(m_display, 1);
    m_workspaceCommit.notify = onWorkspaceCommit;
    wl_signal_add(&m_workspaceManager->events.commit, &m_workspaceCommit);

    m_sessionLockManager = wlr_session_lock_manager_v1_create(m_display);
    m_newSessionLock.notify = onNewSessionLock;
    wl_signal_add(&m_sessionLockManager->events.new_lock, &m_newSessionLock);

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
    m_shortcutsInhibitManager = wlr_keyboard_shortcuts_inhibit_v1_create(m_display);
    if (m_shortcutsInhibitManager == nullptr) {
      throw std::runtime_error("failed to create keyboard-shortcuts-inhibit manager");
    }
    m_newShortcutsInhibitor.notify = onNewShortcutsInhibitor;
    wl_signal_add(&m_shortcutsInhibitManager->events.new_inhibitor, &m_newShortcutsInhibitor);

    wlr_screencopy_manager_v1_create(m_display);
    m_screenshots.initialize(*this);
    wlr_ext_output_image_capture_source_manager_v1_create(m_display, 1);
    wlr_ext_image_copy_capture_manager_v1* imageCopyManager =
        wlr_ext_image_copy_capture_manager_v1_create(m_display, 1);
    if (imageCopyManager == nullptr) {
      throw std::runtime_error("failed to create image-copy-capture manager");
    }
    m_newImageCopySession.notify = onNewImageCopySession;
    wl_signal_add(&imageCopyManager->events.new_session, &m_newImageCopySession);
    m_captureScaleProtocol = std::make_unique<CaptureScaleProtocol>(*this);
    m_outputRegionCaptureProtocol = std::make_unique<OutputRegionCaptureProtocol>(*this);
    m_toplevelIconProtocol = std::make_unique<ToplevelIconProtocol>(m_display);

    // Create the manager so apply/test listeners stay wired, but leave heads empty (see updateOutputManagerConfig).
    // Advertising a full configuration on bind currently takes down the desktop shell from this flake.
    m_outputManager = wlr_output_manager_v1_create(m_display);
    m_outputManagerApply.notify = onOutputManagerApply;
    wl_signal_add(&m_outputManager->events.apply, &m_outputManagerApply);
    m_outputManagerTest.notify = onOutputManagerTest;
    wl_signal_add(&m_outputManager->events.test, &m_outputManagerTest);

    m_activation = std::make_unique<Activation>(*this, m_display);

    m_cursor = std::make_unique<Cursor>(*this);
    // Registered after the cursor attaches to the layout: wlr_cursor's own listener clamps the pointer first.
    m_outputLayoutChange.notify = onOutputLayoutChange;
    wl_signal_add(&m_outputLayout->events.change, &m_outputLayoutChange);
    m_seat = std::make_unique<Seat>(*this);
    m_tabletDevices = std::make_unique<TabletDevices>(*this);
    m_inputMethodRelay = std::make_unique<InputMethodRelay>(*this);
    m_keyboards = std::make_unique<Keyboards>(*this);
    m_gestures = std::make_unique<Gestures>(*this);
    m_overview = std::make_unique<Overview>(*this);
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
  namespace {
    // wlroots never announces ext-image-copy-capture cursor sessions and their struct is private, so the only
    // public trace of "this client asked for cursor metadata for this source" is the update listener the session
    // attaches to that source's cursor. Probing it per source keeps a cursor session bound to output A from
    // pacing the same client's pixel-only capture of output B. The seat is only what the interface takes; the
    // output source ignores it.
    constexpr std::string_view kSourceInterface = "ext_image_capture_source_v1";

    struct CursorSessionProbe {
      const wlr_output* output = nullptr;
      wlr_seat* seat = nullptr;
      bool found = false;
    };

    wl_iterator_result probeCursorSession(wl_resource* resource, void* data) {
      auto* probe = static_cast<CursorSessionProbe*>(data);
      const char* klass = wl_resource_get_class(resource);
      if (klass == nullptr || std::string_view(klass) != kSourceInterface) {
        return WL_ITERATOR_CONTINUE;
      }
      wlr_ext_image_capture_source_v1* source = wlr_ext_image_capture_source_v1_from_resource(resource);
      if (source == nullptr || wlr_output_try_from_ext_image_capture_source_v1(source) != probe->output) {
        return WL_ITERATOR_CONTINUE;
      }
      // Only a live cursor session for exactly this source has a listener here; its destroy path removes it.
      const wlr_ext_image_capture_source_v1_cursor* cursor = source->impl->get_pointer_cursor(source, probe->seat);
      if (cursor != nullptr && !wl_list_empty(&cursor->events.update.listener_list)) {
        probe->found = true;
        return WL_ITERATOR_STOP;
      }
      return WL_ITERATOR_CONTINUE;
    }
  } // namespace

  bool Server::outputCaptured(const wlr_output* output) const {
    return output != nullptr
        && std::ranges::any_of(m_imageCopySessions, [output](const std::unique_ptr<ImageCopySessionWatch>& watch) {
             return watch->session != nullptr && watch->output == output;
           });
  }

  bool Server::hasCopyCaptureFor(const wlr_output* output) const {
    if (output == nullptr) {
      return false;
    }
    for (const auto& watch : m_imageCopySessions) {
      if (watch->session == nullptr || watch->output != output) {
        continue;
      }
      wl_client* client = wl_resource_get_client(watch->session->resource);
      if (client == nullptr) {
        continue;
      }
      CursorSessionProbe probe{.output = output, .seat = m_seat != nullptr ? m_seat->wlr() : nullptr};
      wl_client_for_each_resource(client, probeCursorSession, &probe);
      if (probe.found) {
        return true;
      }
    }
    return false;
  }

  Server::~Server() {
    if (m_clearActivationEnvironment && !m_clearActivationEnvironment()) {
      kLog.warn("failed to clear the D-Bus display environment");
    }
    m_greeter.stop();
    m_screenshots.cancel();
    m_stopping = true;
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
    if (m_greeterLayoutIdle != nullptr) {
      wl_event_source_remove(m_greeterLayoutIdle);
    }
    if (m_cursor != nullptr) {
      m_cursor->finishToplevelDrag(false);
    }
    if (m_sessionExitResultSource != nullptr) {
      wl_event_source_remove(m_sessionExitResultSource);
    }
    if (m_sessionExitResultFd >= 0) {
      close(m_sessionExitResultFd);
    }
    if (m_rendererRecoveryIdle != nullptr) {
      wl_event_source_remove(m_rendererRecoveryIdle);
      m_rendererRecoveryIdle = nullptr;
    }
    if (m_suspensionSyncIdle != nullptr) {
      wl_event_source_remove(m_suspensionSyncIdle);
      m_suspensionSyncIdle = nullptr;
    }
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
    wl_list_remove(&m_newSessionLock.link);
    wl_list_remove(&m_newPointerConstraint.link);
    wl_list_remove(&m_newVirtualKeyboard.link);
    wl_list_remove(&m_newVirtualPointer.link);
    wl_list_remove(&m_newIdleInhibitor.link);
    wl_list_remove(&m_newShortcutsInhibitor.link);
    wl_list_remove(&m_newImageCopySession.link);
    // The manager listener is gone, so no new track can appear. Unlink each
    // session's destroy listener before freeing its track: otherwise a session
    // that outlives this point in teardown still holds a wl_listener pointing
    // into memory we're about to free, and its destroy signal firing later is a
    // use-after-free.
    for (const auto& track : m_imageCopySessions) {
      wl_list_remove(&track->destroy.link);
    }
    m_imageCopySessions.clear();
    m_activation.reset();
    wl_list_remove(&m_workspaceCommit.link);
    wl_list_remove(&m_setGamma.link);
    wl_list_remove(&m_outputManagerApply.link);
    wl_list_remove(&m_outputManagerTest.link);
    wl_list_remove(&m_outputLayoutChange.link);
    wl_list_remove(&m_rendererLost.link);
    wl_list_remove(&m_toplevelCaptureRequest.link);
    wl_list_remove(&m_keyboardFocusChange.link);
    // Scratchpad workspaces reference their output's group and their windows; park them while both still exist.
    if (m_scratchpadManager != nullptr) {
      for (const auto& output : m_outputs) {
        m_scratchpadManager->releaseOutput(output.get());
      }
    }
    m_configWatcher.reset();
    m_ipc.reset();
    m_insertHint.reset();
    // Each snapshot destroys its own scene tree.
    m_closeSnapshots.clear();
    m_overview.reset();
    m_sessionLock.reset();
    m_lockedHint.reset();
    m_layerSurfaces.clear();
    m_focus.cancelHoverRaise();
    m_registry.clear();
    // After the views, which hold listeners on X11 surfaces, and before the seat, which unmanaged X11 windows release
    // keyboard focus through. The Xwayland client itself goes with the other Wayland clients below.
    m_xwayland.reset();
    m_eisInput.reset();
    m_keyboards.reset();
    m_manualShortcutsInhibit.clear();
    // The backend destroys physical input devices below, after the seat and cursor; detach their watchers first.
    m_pointers.reset();
    m_touchDevices.reset();
    m_tabletDevices.reset();
    m_switches.reset();
    m_outputs.clear();
    m_workspaceInventory.clearParked();
    m_inputMethodRelay.reset();
    m_seat.reset();
    // Holds listeners on the wlr_cursor's gesture signals. wlr_cursor_destroy
    // asserts its signal lists are empty, so this must precede the cursor.
    m_gestures.reset();
    m_cursor.reset();

    if (m_backgroundFrameTimer != nullptr) {
      wl_event_source_remove(m_backgroundFrameTimer);
      m_backgroundFrameTimer = nullptr;
    }
    if (m_backgroundRenderTimer != nullptr) {
      wl_event_source_remove(m_backgroundRenderTimer);
      m_backgroundRenderTimer = nullptr;
    }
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
    effectRegistry().clear();
    wlr_renderer_destroy(m_renderer);
    m_backendManager.reset();
    m_backend = nullptr;
    m_session = nullptr;
    wl_display_destroy(m_display);
  }

  const ColorDescription* Server::surfaceImageDescription(wlr_surface* surface) const {
    if (m_colorManager != nullptr) {
      if (const ColorDescription* description = m_colorManager->surfaceDescription(surface)) {
        return description;
      }
    }
    return nullptr;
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

  const ColorDescription* Server::surfaceTreeHdrDescription(wlr_surface* surface) const {
    struct Context {
      const Server* server;
      const ColorDescription* description = nullptr;
    } context{.server = this};

    wlr_surface_for_each_surface(
        surface,
        [](wlr_surface* candidate, int, int, void* data) {
          auto* context = static_cast<Context*>(data);
          if (context->description != nullptr) {
            return;
          }
          const ColorDescription* description = context->server->surfaceImageDescription(candidate);
          if (description == nullptr) {
            return;
          }
          const ColorManager* colorManager = context->server->colorManager();
          if (colorManager != nullptr && colorManager->surfaceRequiresHdrOutput(candidate)) {
            context->description = description;
          }
        },
        &context
    );
    return context.description;
  }

  void Server::updateColorPreferences() {
    if (m_colorManager != nullptr) {
      m_colorManager->updatePreferredDescriptions();
    }
  }

  bool Server::startGreeter(const char* executable) {
    m_loginSession = true;
    m_greeterLayout = readGreeterLayout(std::getenv("UMBRIEL_GREETER_OUTPUTS"));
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
    m_startTime = std::chrono::steady_clock::now();
    return m_greeter.start(m_display, executable, GreeterProcess::Mode::Login, [this] { stop(); });
  }

  bool Server::startBackend() {
    if (!m_nested && m_session != nullptr && m_backendManager->native()) {
      m_handoff.connectManager();
    }
    m_keyboards->refreshSystemKeymap();
    if (!wlr_backend_start(m_backend)) {
      wlr_log(WLR_ERROR, "failed to start backend");
      return false;
    }
    m_backendManager->markStarted();
    if (m_greeterLayout) {
      finishGreeterLayout();
    }
    if (m_handoff.connected() && (!m_session->active || std::ranges::none_of(m_outputs, [](const auto& output) {
          return output->wlr() && output->wlr()->enabled;
        }))) {
      kLog.error("no active output for login handoff");
      return false;
    }
    m_handoff.ready();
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

    ServiceReadyPipe dinitReady("UMBRIEL_DINIT_READY_FD");
    if (!m_nested && dinitReady.present()) {
      if (!dinitReady.valid()) {
        kLog.error("invalid session readiness pipe: {}", std::strerror(errno));
        return false;
      }
      const std::string executable = resolveExecutable("dinitctl");
      const char* socketPath = std::getenv("DINIT_SOCKET_PATH");
      const char* runtime = std::getenv("XDG_RUNTIME_DIR");
      const char* home = std::getenv("HOME");
      const std::string controlSocket = socketPath != nullptr && socketPath[0] != '\0' ? socketPath
          : runtime != nullptr && runtime[0] != '\0' ? std::string(runtime) + "/dinitctl"
          : home != nullptr                          ? std::string(home) + "/.dinitctl"
                                                     : "";
      if (executable.empty() || controlSocket.empty()) {
        kLog.error("cannot locate the dinit session controller");
        return false;
      }
      m_dinitControlCommand = shellQuote(executable) + " --user --socket-path " + shellQuote(controlSocket);
      m_sessionShutdownAvailable = true;
    }
    // Capture login values before startup replaces the cursor and consumes NOTIFY_SOCKET.
    // Standalone dinit sessions leave the graphical cleanup to the launcher.
    std::function<bool()> clearActivation;
    if (!m_nested && (m_dinitControlCommand.empty() || !desktopId.empty())) {
      clearActivation = activationCleanup(!desktopId.empty());
    }
    const char* socket = wl_display_add_socket_auto(m_display);
    if (socket == nullptr) {
      wlr_log(WLR_ERROR, "failed to add Wayland socket");
      return false;
    }
    m_socketName = socket;
    if (!startBackend()) {
      return false;
    }

    // Move the mouse cursor to the first output with "focus_at_startup" enabled, if any.
    for (const auto& output : m_outputs) {
      const OutputRule* rule = findOutputRule(config(), output->identity());
      if (rule == nullptr || !rule->focusAtStartup || !output->desktopEnabled()) {
        continue;
      }
      wlr_box box{};
      wlr_output_layout_get_box(m_outputLayout, output->wlr(), &box);
      if (box.width <= 0 || box.height <= 0) {
        continue;
      }
      m_cursor->warpToPreservingFocus(box.x + box.width / 2.0, box.y + box.height / 2.0);
      break;
    }

    wl_event_loop* loop = wl_display_get_event_loop(m_display);
    m_applicationScopesRequired =
        !m_nested && m_dinitControlCommand.empty() && isDirectSystemdService(getpid(), std::getenv("SYSTEMD_EXEC_PID"));
    const char* inheritedNotifySocket = std::getenv("NOTIFY_SOCKET");
    const std::string notifySocket =
        m_applicationScopesRequired && inheritedNotifySocket != nullptr ? inheritedNotifySocket : "";
    unsetenv("NOTIFY_SOCKET");
    if (m_applicationScopesRequired) {
      m_systemdRunExecutable = resolveExecutable("systemd-run");
      m_systemctlExecutable = resolveExecutable("systemctl");
      m_systemdControlEnvironment = captureSystemdControlEnvironment();
      const std::string ownerUnit = currentSystemdUnit();
      const std::string expectedUnit = desktopId.empty() ? "umbriel.service" : "umbriel@" + desktopId + ".service";
      m_sessionShutdownAvailable = ownerUnit == expectedUnit && !m_systemctlExecutable.empty();
      if (m_systemdRunExecutable.empty()) {
        kLog.warn("application scope isolation unavailable: systemd-run was not found on PATH");
      } else if (ownerUnit.empty()) {
        kLog.warn("application scope isolation unavailable: cannot identify the compositor unit");
      } else {
        m_applicationScopePartOfProperty = "--property=PartOf=umbriel-session.target";
        m_applicationScopeBindsToProperty = "--property=BindsTo=" + ownerUnit;
        m_applicationScopeAfterProperty = "--property=After=" + ownerUnit;
        m_applicationScopeEnvironmentArguments = applicationScopeEnvironmentArguments(config().environment.variables);
        kLog.info("application processes will use transient scopes under app.slice");
      }
    }

    // Point new clients at us. Drop WAYLAND_SOCKET so children do not keep the
    // parent compositor connection (libwayland prefers it over WAYLAND_DISPLAY).
    setenv("WAYLAND_DISPLAY", m_socketName.c_str(), true);
    unsetenv("WAYLAND_SOCKET");
    kLog.info("running on WAYLAND_DISPLAY={}", m_socketName);

    // Keep clients on hidden workspaces receiving wl_surface.frame ticks
    // (see kBackgroundFrameIntervalMs and Server::onBackgroundFrameTimer).
    m_backgroundFrameTimer =
        wl_event_loop_add_timer(wl_display_get_event_loop(m_display), onBackgroundFrameTimer, this);
    // Armed only while a window no output draws has a background_render rule.
    m_backgroundRenderTimer =
        wl_event_loop_add_timer(wl_display_get_event_loop(m_display), onBackgroundRenderTimer, this);
    setenv(
        "UMBRIEL_SOCKET",
        (std::string(std::getenv("XDG_RUNTIME_DIR") ?: "") + "/umbriel-" + m_socketName + ".sock").c_str(), true
    );
    m_ipc = std::make_unique<Ipc>(*this, m_socketName);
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
      m_xwayland = std::make_unique<Xwayland>(*this);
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
    if (!m_nested) {
      const std::string command =
          sessionEnvironmentCommand(!notifySocket.empty(), m_dinitControlCommand, !desktopId.empty());
      if (!runShellCommand(command)) {
        kLog.error("session environment synchronization failed: {}", std::strerror(errno));
        if (!notifySocket.empty() || !m_dinitControlCommand.empty()) {
          return false;
        }
      } else {
        m_clearActivationEnvironment = std::move(clearActivation);
      }
    }
    if (!m_nested && m_session != nullptr && m_backendManager->native()) {
      m_lockedHint = std::make_unique<LockedHint>(loop);
    }
    applyConfiguredEnvironment();

    // Initial libinput switch events are dispatched synchronously inside
    // wlr_backend_start(). Publish their settled aggregate only after IPC and
    // the configured child environment are ready.
    m_switches->start();

    m_startTime = std::chrono::steady_clock::now();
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
        const ConfigReloadResult result = reloadConfig();
        handleConfigReload(result);
      });
      m_configWatcher->watch(configWatchPaths());
    }
    m_overlays->start(config().general.showCheatsheet);
    showConfigDiagnostics();
    if (!notifyServiceReady(notifySocket) || (!m_nested && !dinitReady.notify())) {
      kLog.error("failed to report session readiness: {}", std::strerror(errno));
      return false;
    }
    if (startupCmd != nullptr) {
      spawn(startupCmd);
    }
    for (const std::string& command : config().general.autostart) {
      spawn(command.c_str());
    }
    return true;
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
    for (const auto& output : m_outputs) {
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
    if (!m_stopping) {
      return;
    }
    if (m_handoff.connected()) {
      // Ignore client input while dispatching device releases on the outgoing seat.
      m_sessionLocked = true;
      m_focus.clearNormalFocus();
      if (!m_sessionExitRequested) {
        m_handoff.prepareExit();
      }
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
    while (m_session == nullptr || (m_backendManager->session() != nullptr && m_session->active)) {
      bool complete = true;
      for (const auto& output : m_outputs) {
        if (!output->advanceHandoff()) {
          complete = false;
        }
      }
      const auto remaining =
          std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
      if (complete
          || remaining.count() <= 0
          || wl_event_loop_dispatch(wl_display_get_event_loop(m_display), static_cast<int>(remaining.count())) < 0) {
        for (const auto& output : m_outputs) {
          output->finishHandoff();
        }
        m_handoff.retire(wl_display_get_event_loop(m_display));
        break;
      }
    }
  }

  void Server::stop() {
    m_stopping = true;
    m_greeter.stop();
    m_permissions->failGlobalShortcuts();
    if (m_globalShortcuts != nullptr) {
      m_globalShortcuts->suspend();
      wl_display_flush_clients(m_display);
    }
    updateDrmLeaseState();
    wl_display_terminate(m_display);
  }

  void Server::requestSessionExit() {
    if (m_stopping || m_sessionExitRequested) {
      return;
    }
    if (!m_sessionShutdownAvailable) {
      stop();
      return;
    }
    // Managed shutdown can unmap the desktop before the compositor receives SIGTERM.
    if (m_handoff.connected()) {
      m_sessionLocked = true;
      m_focus.clearNormalFocus();
      m_handoff.prepareExit();
      for (const auto& output : m_outputs) {
        (void)output->advanceHandoff();
      }
    }
    m_sessionExitRequested = true;
    int resultPipe[2]{-1, -1};
    if (pipe2(resultPipe, O_CLOEXEC | O_NONBLOCK) != 0) {
      kLog.error("cannot create session shutdown pipe: {}", std::strerror(errno));
      stop();
      return;
    }
    m_sessionExitResultSource = wl_event_loop_add_fd(
        wl_display_get_event_loop(m_display), resultPipe[0], WL_EVENT_READABLE,
        [](int fd, uint32_t mask, void* data) {
          auto* server = static_cast<Server*>(data);
          char result = 0;
          ssize_t size = 0;
          do {
            size = read(fd, &result, sizeof(result));
          } while (size < 0 && errno == EINTR);
          if (size < 0 && errno == EAGAIN && (mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR)) == 0) {
            return 0;
          }
          wl_event_source_remove(server->m_sessionExitResultSource);
          server->m_sessionExitResultSource = nullptr;
          close(fd);
          server->m_sessionExitResultFd = -1;
          if (size != 1 || result != 'x') {
            kLog.error("session shutdown request failed; stopping the compositor directly");
            server->stop();
          }
          return 0;
        },
        this
    );
    if (m_sessionExitResultSource == nullptr) {
      close(resultPipe[0]);
      close(resultPipe[1]);
      kLog.error("cannot monitor the session shutdown request");
      stop();
      return;
    }
    m_sessionExitResultFd = resultPipe[0];
    const std::string command = m_dinitControlCommand.empty()
        ? shellQuote(m_systemctlExecutable)
            + " --user start --job-mode=replace-irreversibly --no-block umbriel-shutdown.target 1>&2 && printf x"
        : m_dinitControlCommand + " stop --force --no-wait umbriel 1>&2 && printf x";
    const pid_t pid = fork();
    if (pid == 0) {
      resetChildSignalState();
      restoreFileDescriptorLimit();
      close(resultPipe[0]);
      if (dup2(resultPipe[1], STDOUT_FILENO) < 0
          || fcntl(STDOUT_FILENO, F_SETFD, 0) < 0
          || !closeChildFileDescriptors()
          || (m_dinitControlCommand.empty() && !restoreSystemdControlEnvironment(m_systemdControlEnvironment))) {
        _exit(1);
      }
      execl("/bin/sh", "/bin/sh", "-c", command.c_str(), nullptr);
      _exit(1);
    }
    if (pid < 0) {
      kLog.error("cannot fork the session shutdown request: {}", std::strerror(errno));
      stop();
    }
    close(resultPipe[1]);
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

  HintRect& Server::insertHint() {
    if (m_insertHint == nullptr) {
      m_insertHint = std::make_unique<HintRect>(*this, m_sceneRoots->tree(SceneRoot::Drag));
    }
    return *m_insertHint;
  }

  void Server::hideInsertHint() {
    if (m_insertHint != nullptr) {
      m_insertHint->hideImmediate();
    }
  }

  void Server::setEffectLightLayer(bool present) {
    // Effects can ask before the scene exists.
    if (m_sceneRoots != nullptr) {
      m_sceneRoots->setEffectLight(present);
    }
  }

  void Server::spawn(
      const char* command, const char* description, bool withActivationToken, bool floating,
      std::string_view scratchpad, int stdinFd
  ) {
    if (m_socketName.empty()) {
      kLog.error("cannot spawn before the Wayland socket exists");
      return;
    }

    const bool scopeRequired = m_applicationScopesRequired;
    if (scopeRequired
        && (m_systemdRunExecutable.empty()
            || m_applicationScopePartOfProperty.empty()
            || m_applicationScopeBindsToProperty.empty()
            || m_applicationScopeAfterProperty.empty())) {
      kLog.error("cannot launch application because systemd scope isolation is unavailable");
      return;
    }
    const std::string scopeUnitName = scopeRequired
        ? "app-umbriel-" + std::to_string(getpid()) + "-" + std::to_string(m_nextApplicationScopeId++) + ".scope"
        : "";
    const std::string scopeUnitArgument = scopeRequired ? "--unit=" + scopeUnitName : "";

    wlr_xdg_activation_token_v1* launchToken = nullptr;
    std::string launchTokenName;
    if (withActivationToken && m_activation != nullptr) {
      launchToken = m_activation->createLaunchToken();
      if (launchToken != nullptr) {
        const char* name = wlr_xdg_activation_token_v1_get_name(launchToken);
        if (name != nullptr) {
          launchTokenName = name;
        }
      }
    }

    pid_t pid = fork();
    if (pid < 0) {
      if (launchToken != nullptr) {
        wlr_xdg_activation_token_v1_destroy(launchToken);
      }
      kLog.error("cannot launch application: fork failed");
      return;
    }
    if (pid == 0) {
      resetChildSignalState();
      restoreFileDescriptorLimit();
      if (stdinFd >= 0 && dup2(stdinFd, STDIN_FILENO) < 0) {
        _exit(1);
      }
      if (scopeRequired
          && (!closeChildFileDescriptors() || !restoreSystemdControlEnvironment(m_systemdControlEnvironment))) {
        _exit(1);
      }
      setenv("WAYLAND_DISPLAY", m_socketName.c_str(), 1);
      unsetenv("WAYLAND_SOCKET");
      // The input emulation endpoint is for Xwayland only.
      unsetenv("LIBEI_SOCKET");
      if (m_xwayland != nullptr) {
        setenv("DISPLAY", m_xwayland->displayName(), 1);
      } else {
        // Avoid X11/XWayland fallback into the parent session.
        unsetenv("DISPLAY");
      }
      if (!launchTokenName.empty()) {
        setenv("XDG_ACTIVATION_TOKEN", launchTokenName.c_str(), 1);
        setenv("DESKTOP_STARTUP_ID", launchTokenName.c_str(), 1);
        setenv(kLaunchTokenEnvironment.data(), launchTokenName.c_str(), 1);
      } else {
        unsetenv("XDG_ACTIVATION_TOKEN");
        unsetenv("DESKTOP_STARTUP_ID");
        unsetenv(kLaunchTokenEnvironment.data());
      }
      if (scopeRequired) {
        execApplicationInScope(
            m_systemdRunExecutable.c_str(), scopeUnitArgument.c_str(), m_applicationScopePartOfProperty.c_str(),
            m_applicationScopeBindsToProperty.c_str(), m_applicationScopeAfterProperty.c_str(),
            m_applicationScopeEnvironmentArguments, command
        );
      }
      execl("/bin/sh", "/bin/sh", "-c", command, nullptr);
      _exit(1);
    }

    if (launchToken != nullptr) {
      m_activation->track(launchToken, true, pid, floating, scratchpad);
    }
    // Bound the label and the command so a long one cannot push the pid and unit past the log line cap; those two
    // are the only trace a program that starts nothing leaves. Bytes, not display width: a run of zero-width
    // characters has no width to count but still fills the line.
    constexpr std::size_t kMaxLabelBytes = 1024;
    const auto bounded = [](const char* text) {
      std::string_view view = text;
      if (view.size() <= kMaxLabelBytes) {
        return std::string(view);
      }
      std::size_t end = kMaxLabelBytes;
      while (end > 0 && (static_cast<unsigned char>(view[end]) & 0xC0U) == 0x80U) {
        --end;
      }
      return std::string(view.substr(0, end)) + "…";
    };
    const char* label = description == nullptr ? command : description;
    const std::string boundedLabel = bounded(label);
    const std::string commandField =
        description == nullptr ? std::string() : std::format(", command '{}'", bounded(command));
    const std::string ownerUnit = scopeRequired ? std::format(", unit {}", scopeUnitName) : std::string();
    kLog.info(
        "launch requested for '{}' (pid {}{}{}) on WAYLAND_DISPLAY={}", boundedLabel, pid, ownerUnit, commandField,
        m_socketName
    );
  }

  void Server::addEmulatedKeyboard(wlr_input_device* device) {
    m_keyboards->add(device);
    updateSeatCapabilities();
  }

  void Server::addEmulatedPointer(wlr_input_device* device) { m_pointers->add(device); }

  void Server::updateSeatCapabilities() { m_seat->updateCapabilities(!m_keyboards->empty(), !m_touchDevices->empty()); }

  Server::CloseSnapshot::CloseSnapshot(
      Server& server, CloseSnapshotId id, Output* output, wlr_scene_tree* tree, wlr_scene_tree* content,
      std::vector<BorderSnapshot> borders, const wlr_box& box, CloseSnapshotOverrides overrides, ShadowSnapshot shadow,
      const ChromeFrame& frame
  )
      : m_server(&server), m_id(id), m_tree(tree), m_content(content != nullptr ? content : tree), m_output(output),
        m_event(overrides.event), m_effect(std::move(overrides.effect)), m_overviewCard(overrides.overviewCard),
        m_captured(box), m_canvasX(tree->node.x), m_canvasY(tree->node.y), m_borders(std::move(borders)),
        m_shadow(shadow) {
    // Undo the parent's map to retain the node-local correction when its canvas
    // moves. Workspace offsets must not discard an interrupted resize's scale.
    const auto localPresentation = [](wlr_scene_node* node) {
      int lx = 0;
      int ly = 0;
      wlr_scene_node_coords(node, &lx, &ly);
      const wlr_box origin{lx, ly, 1, 1};
      wlr_fbox presented{};
      wlr_scene_node_get_presentation_box(node, &origin, &presented);
      wlr_fbox parentPresentation{static_cast<double>(lx), static_cast<double>(ly), 1, 1};
      if (node->parent != nullptr) {
        wlr_scene_node_get_presentation_box(&node->parent->node, &origin, &parentPresentation);
      }
      return wlr_fbox{
          (presented.x - parentPresentation.x) / parentPresentation.width,
          (presented.y - parentPresentation.y) / parentPresentation.height,
          presented.width / parentPresentation.width,
          presented.height / parentPresentation.height,
      };
    };
    m_capturedPresentation = localPresentation(m_overviewCard ? &m_content->node : &m_tree->node);
    if (m_shadow.tree != nullptr) {
      m_capturedShadowPresentation = localPresentation(&m_shadow.tree->node);
    }

    m_frame = frame;
    m_builtinFade = config().animation.enabled
        && m_event == AnimationEvent::WindowsOut
        && overrides.style != WindowAnimationStyle::Slide;
    m_blurBackground =
        output != nullptr && tree->node.parent == output->layerTree(ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND);
    // Retained until destruction so pruning the last runtime root on reload
    // cannot drop the capture exclusion this closing copy still needs.
    const fx_effect_requirements requirements = wlr_scene_node_effect_requirements(&tree->node);
    m_retainedPersistent = requirements.persistent;
    m_retainedInPlace = requirements.in_place;
    m_retainedLight = requirements.light;
    server.effects().retainRequirements(requirements);
    if (m_shadow.node != nullptr) {
      m_shadowWidth = m_shadow.node->width;
      m_shadowHeight = m_shadow.node->height;
      m_shadowHole = m_shadow.node->clipped_region.area;
    }
    if (!m_overviewCard && box.width > 0 && box.height > 0) {
      const wlr_box clip{.x = 0, .y = 0, .width = box.width, .height = box.height};
      wlr_scene_tree_set_clip(m_content, &clip);
    }
    struct CaptureCtx {
      std::vector<Buffer>* buffers;
    } ctx{&m_buffers};
    wlr_scene_node_for_each_buffer(
        &m_tree->node,
        [](wlr_scene_buffer* buffer, int, int, void* data) {
          auto& ctx = *static_cast<CaptureCtx*>(data);
          int width = buffer->dst_width;
          int height = buffer->dst_height;
          if (width <= 0 || height <= 0) {
            width = buffer->buffer != nullptr ? buffer->buffer->width : 0;
            height = buffer->buffer != nullptr ? buffer->buffer->height : 0;
          }
          ctx.buffers->push_back({
              .node = buffer,
              .baseOpacity = buffer->opacity,
              .x = buffer->node.x,
              .y = buffer->node.y,
              .width = width,
              .height = height,
          });
        },
        &ctx
    );
    const auto captureNodes = [&](auto&& visit, wlr_scene_tree* tree) -> void {
      wlr_scene_node* node;
      wl_list_for_each(node, &tree->children, link) {
        if (node->type == WLR_SCENE_NODE_TREE) {
          visit(visit, wlr_scene_tree_from_node(node));
        } else if (node->type == WLR_SCENE_NODE_RECT) {
          auto* rect = wlr_scene_rect_from_node(node);
          m_rects.push_back(
              {rect,
               {rect->color[0], rect->color[1], rect->color[2], rect->color[3]},
               {node->x, node->y, rect->width, rect->height},
               {rect->corners.top_left, rect->corners.top_right, rect->corners.bottom_right, rect->corners.bottom_left}}
          );
        } else if (node->type == WLR_SCENE_NODE_BLUR) {
          auto* blur = wlr_scene_blur_from_node(node);
          m_blurs.push_back({
              blur,
              blur->alpha,
              {node->x, node->y, blur->width, blur->height},
              {blur->corners.top_left, blur->corners.top_right, blur->corners.bottom_right, blur->corners.bottom_left},
          });
        }
      }
    };
    captureNodes(captureNodes, m_tree);
    m_alpha.snap(1.0);
    if (overrides.held) {
      m_held = true;
      return;
    }
    m_alpha.retarget(0.0, overrides.durationMs, overrides.curve);

    if (effectRegistry().animationEffect(m_event, m_effect ? &*m_effect : nullptr) == nullptr) {
      if (overrides.style == WindowAnimationStyle::Slide) {
        m_slide.snap(0.0);
        m_slide.retarget(80.0, overrides.durationMs, overrides.curve);
      } else if (overrides.style == WindowAnimationStyle::Zoom) {
        m_shrinkTo = 0.5;
      } else if (overrides.style == WindowAnimationStyle::Popin) {
        m_shrinkTo = std::clamp(overrides.scale, 0.1, 1.0);
      }
    }
  }

  Server::CloseSnapshot::~CloseSnapshot() {
    if (m_server != nullptr) {
      m_server->unregisterAnimatable(this);
    }
    if (m_shadow.tree != nullptr) {
      wlr_scene_node_destroy(&m_shadow.tree->node);
    }
    if (m_tree != nullptr) {
      wlr_scene_node_destroy(&m_tree->node);
    }
    if (m_blurBackground && m_output != nullptr) {
      m_output->markBlurBackgroundDirty();
    }
    if (m_server != nullptr) {
      m_server->effects().releaseRequirements(
          {.persistent = m_retainedPersistent, .in_place = m_retainedInPlace, .light = m_retainedLight}
      );
    }
  }

  void Server::CloseSnapshot::applyShrink(int width, int height) {
    // Every border in a snapshot comes from one window, so the first one carries its ring.
    const BorderSnapshot captured = m_borders.empty() ? BorderSnapshot{} : m_borders.front();
    // Once the box is thinner than its own ring, shrink the ring with it so the decorated geometry collapses
    // continuously instead of disappearing in one frame.
    const int fullExtent = captured.innerWidth + captured.outerWidth;
    const double ringScale =
        fullExtent > 0 ? std::clamp(static_cast<double>(std::min(width, height)) / (2 * fullExtent), 0.0, 1.0) : 1.0;
    const int innerWidth = static_cast<int>(std::lround(captured.innerWidth * ringScale));
    const int outerWidth = static_cast<int>(std::lround(captured.outerWidth * ringScale));
    const int radius = static_cast<int>(std::lround(captured.cornerRadius * ringScale));
    const int padding = static_cast<int>(std::lround(captured.padding * ringScale));
    const auto shrunk = [](int value, int extent, int captured) {
      return captured > 0 ? static_cast<int>(std::lround(static_cast<double>(value) * extent / captured)) : 0;
    };
    ChromeFrame frame = m_frame;
    frame.extension = {
        .top = shrunk(m_frame.extension.top, height, m_captured.height),
        .bottom = shrunk(m_frame.extension.bottom, height, m_captured.height),
        .left = shrunk(m_frame.extension.left, width, m_captured.width),
        .right = shrunk(m_frame.extension.right, width, m_captured.width),
    };
    const BorderRing ring = makeFrameRing(width, height, frame, radius, innerWidth, outerWidth, padding);
    const bool ringVisible = innerWidth + outerWidth > 0;
    const FrameExtension wrapped = frame.borderExtension();
    wlr_box treeClip = m_borders.empty() || !ringVisible
        ? wlr_box{-wrapped.left, -wrapped.top, width + wrapped.left + wrapped.right, height + wrapped.top + wrapped.bottom}
        : ring.box;
    // A frozen drag deformation draws past the box by its slot's expand.
    const int expand = wlr_scene_node_animation_expand(&m_tree->node);
    treeClip = {treeClip.x - expand, treeClip.y - expand, treeClip.width + 2 * expand, treeClip.height + 2 * expand};
    wlr_scene_tree_set_clip(m_tree, &treeClip);

    if (m_content != nullptr && m_captured.width > 0 && m_captured.height > 0) {
      // Scale the frozen buffers into the shrinking box just like a live view's presented resize. The windows_out
      // AnimatedValue remains the sole lifecycle clock.
      const double scaleX = static_cast<double>(width) / m_captured.width;
      const double scaleY = static_cast<double>(height) / m_captured.height;
      for (const Buffer& buffer : m_buffers) {
        wlr_scene_node_set_position(
            &buffer.node->node, static_cast<int>(std::lround(buffer.x * scaleX)),
            static_cast<int>(std::lround(buffer.y * scaleY))
        );
        wlr_scene_buffer_set_dest_size(
            buffer.node, std::max(1, static_cast<int>(std::lround(buffer.width * scaleX))),
            std::max(1, static_cast<int>(std::lround(buffer.height * scaleY)))
        );
      }
      for (const Rect& rect : m_rects) {
        wlr_scene_node_set_position(
            &rect.node->node, static_cast<int>(std::lround(rect.box.x * scaleX)),
            static_cast<int>(std::lround(rect.box.y * scaleY))
        );
        wlr_scene_rect_set_size(
            rect.node, std::max(1, static_cast<int>(std::lround(rect.box.width * scaleX))),
            std::max(1, static_cast<int>(std::lround(rect.box.height * scaleY)))
        );
        const auto radius = [&](size_t corner) {
          return static_cast<int>(std::lround(rect.radii[corner] * std::min(scaleX, scaleY)));
        };
        wlr_scene_rect_set_corner_radii(rect.node, corner_radii_new(radius(0), radius(1), radius(2), radius(3)));
      }
      for (const Blur& blur : m_blurs) {
        wlr_scene_node_set_position(
            &blur.node->node, static_cast<int>(std::lround(blur.box.x * scaleX)),
            static_cast<int>(std::lround(blur.box.y * scaleY))
        );
        wlr_scene_blur_set_size(
            blur.node, std::max(1, static_cast<int>(std::lround(blur.box.width * scaleX))),
            std::max(1, static_cast<int>(std::lround(blur.box.height * scaleY)))
        );
        const auto radius = [&](size_t corner) {
          return static_cast<int>(std::lround(blur.radii[corner] * std::min(scaleX, scaleY)));
        };
        wlr_scene_blur_set_corner_radii(blur.node, corner_radii_new(radius(0), radius(1), radius(2), radius(3)));
      }
      if (m_content != m_tree) {
        const wlr_box contentClip{0, 0, width, height};
        wlr_scene_tree_set_clip(m_content, &contentClip);
      }
    }

    for (auto& border : m_borders) {
      wlr_scene_node_set_enabled(&border.node->node, ringVisible);
      applyBorderGeometry(border.node, ring, innerWidth, outerWidth);
    }
    if (m_shadow.node != nullptr) {
      const int dw = width - m_captured.width;
      const int dh = height - m_captured.height;
      wlr_scene_tree_set_clip(m_shadow.tree, nullptr);
      wlr_scene_shadow_set_size(m_shadow.node, std::max(0, m_shadowWidth + dw), std::max(0, m_shadowHeight + dh));
      clipped_region shadowClip = m_shadow.node->clipped_region;
      shadowClip.area = {
          m_shadowHole.x,
          m_shadowHole.y,
          std::max(0, m_shadowHole.width + dw),
          std::max(0, m_shadowHole.height + dh),
      };
      wlr_scene_shadow_set_clipped_region(m_shadow.node, shadowClip);
    }
  }

  void Server::CloseSnapshot::applyPresentation() {
    if (!m_visible) {
      // An empty output clip keeps a custom shader's feedback history alive without compositing; a plain snapshot is
      // disabled.
      constexpr wlr_box kEmpty{0, 0, 0, 0};
      const bool animated = wlr_scene_node_set_animation_output_clip(&m_tree->node, &kEmpty);
      wlr_scene_node_set_enabled(&m_tree->node, animated);
      if (m_shadow.tree != nullptr) {
        wlr_scene_node_set_enabled(&m_shadow.tree->node, false);
      }
      return;
    }
    const bool shrinks = m_shrinkTo < 1.0 && m_captured.width > 0 && m_captured.height > 0;
    const double closeProgress = 1.0 - std::clamp(m_alpha.current(), 0.0, 1.0);
    const double scale = shrinks ? std::lerp(1.0, m_shrinkTo, closeProgress) : 1.0;
    if (m_overviewCard) {
      // Transform the complete card about its centre, leaving the parent output clip fixed. Keep the fractional
      // correction that mapped the card's rounded layout onto the output pixels at capture time.
      const auto& base = m_capturedPresentation;
      const double dx = base.x + m_captured.width * base.width * (1.0 - scale) * 0.5;
      const double dy = base.y + m_captured.height * base.height * (1.0 - scale) * 0.5 + m_slide.current();
      if (!wlr_scene_node_set_fractional_transform(&m_content->node, dx, dy, base.width * scale, base.height * scale)) {
        kLog.error("failed to transform overview close snapshot");
      }
      return;
    }
    const int width = std::max(1, static_cast<int>(std::lround(m_captured.width * scale)));
    const int height = std::max(1, static_cast<int>(std::lround(m_captured.height * scale)));
    const int x = m_canvasX + (shrinks ? (m_captured.width - width) / 2 : 0);
    const int y =
        m_canvasY + (shrinks ? (m_captured.height - height) / 2 : 0) + static_cast<int>(std::lround(m_slide.current()));
    wlr_scene_node_set_position(&m_tree->node, x, y);
    if (!wlr_scene_node_set_fractional_transform(
            &m_tree->node, m_capturedPresentation.x + m_fractionalOffsetX,
            m_capturedPresentation.y + m_fractionalOffsetY, m_capturedPresentation.width, m_capturedPresentation.height
        )) {
      kLog.error("failed to store fractional close snapshot presentation");
    }
    if (m_shadow.tree != nullptr) {
      wlr_scene_node_set_position(&m_shadow.tree->node, x, y);
      if (!wlr_scene_node_set_fractional_transform(
              &m_shadow.tree->node, m_capturedShadowPresentation.x + m_fractionalOffsetX,
              m_capturedShadowPresentation.y + m_fractionalOffsetY, m_capturedShadowPresentation.width,
              m_capturedShadowPresentation.height
          )) {
        kLog.error("failed to store fractional close snapshot shadow presentation");
      }
    }
    (void)wlr_scene_node_set_animation_output_clip(&m_tree->node, nullptr);
    wlr_scene_node_set_enabled(&m_tree->node, true);
    if (m_shadow.tree != nullptr) {
      wlr_scene_node_set_enabled(&m_shadow.tree->node, true);
    }
    if (shrinks) {
      applyShrink(width, height);
      return;
    }
    wlr_scene_tree_set_clip(m_tree, nullptr);
    if (m_shadow.tree != nullptr) {
      wlr_scene_tree_set_clip(m_shadow.tree, nullptr);
    }
  }

  void Server::CloseSnapshot::present(
      int canvasX, int canvasY, bool visible, double fractionalOffsetX, double fractionalOffsetY
  ) {
    m_canvasX = canvasX;
    m_canvasY = canvasY;
    m_visible = visible;
    m_fractionalOffsetX = fractionalOffsetX;
    m_fractionalOffsetY = fractionalOffsetY;
    const SceneUpdateBatch batch(m_server->scene());
    applyPresentation();
  }

  void Server::CloseSnapshot::setPadFade(float fade) {
    const float clamped = std::clamp(fade, 0.0F, 1.0F);
    if (m_padFade && clamped == *m_padFade) {
      return;
    }
    m_padFade = clamped;
    applyFade();
  }

  void Server::CloseSnapshot::setFadeReference(float reference) {
    m_fadeReference = std::clamp(reference, 0.0F, 1.0F);
    applyFade();
  }

  void Server::CloseSnapshot::applyFade() {
    // The captured nodes already carry the owner's fade at capture time, so only the change since then is applied.
    float multiplier = 1.0F;
    if (m_padFade) {
      multiplier = m_fadeReference > 0.001F ? *m_padFade / m_fadeReference : 0.0F;
    }
    if (!(multiplier > 0.0F)) {
      multiplier = 0.0F;
    }
    if (multiplier == m_fadeMultiplier) {
      return;
    }
    m_fadeMultiplier = multiplier;
    // A held snapshot shows its captured frame unchanged.
    if (!m_held) {
      const SceneUpdateBatch batch(m_server->scene());
      applyOpacity();
    }
  }

  void Server::CloseSnapshot::reparent(wlr_scene_tree* parent) {
    if (parent == nullptr) {
      return;
    }
    // Shadow first, so the copies still draw above it.
    if (m_shadow.tree != nullptr) {
      wlr_scene_node_reparent(&m_shadow.tree->node, parent);
    }
    wlr_scene_node_reparent(&m_tree->node, parent);
  }

  void Server::CloseSnapshot::applyOpacity() {
    // Overshooting curves can push this out of range; wlr_scene_buffer_set_opacity asserts opacity is in [0, 1].
    const float rawAlpha = std::clamp(static_cast<float>(m_alpha.current()), 0.0F, 1.0F);
    // A lifecycle shader fades the whole snapshot at once, so its buffers and borders stay opaque under it.
    const bool composited =
        effectRegistry().lifecycleEffect(m_event, m_effect ? &*m_effect : nullptr, m_builtinFade) != nullptr;
    const bool builtInSlide = !composited && m_slide.target() != m_slide.from();
    // Keep the moving snapshot visible long enough for slide to read as motion. Fade keeps the configured timeline.
    const float lifecycle = composited ? 1.0F : (builtInSlide ? std::sqrt(rawAlpha) : rawAlpha);
    // An owner's fade scales every captured node, even inside a composite: the shader API has no group-opacity
    // uniform, so it fades each contribution rather than the composed image. The multiplier is relative to the fade
    // the capture already carries, so it can exceed 1 while an interrupted show finishes and restore the pixels.
    const float alpha = lifecycle * m_fadeMultiplier;
    for (const Buffer& buffer : m_buffers) {
      wlr_scene_buffer_set_opacity(buffer.node, std::clamp(buffer.baseOpacity * alpha, 0.0F, 1.0F));
    }
    for (const Rect& rect : m_rects) {
      auto color = rect.color;
      for (float& channel : color) {
        channel *= alpha;
      }
      wlr_scene_rect_set_color(rect.node, color.data());
    }
    for (const Blur& blur : m_blurs) {
      wlr_scene_blur_set_alpha(blur.node, std::clamp(blur.baseAlpha * alpha, 0.0F, 1.0F));
    }
    for (auto& border : m_borders) {
      float innerColor[4];
      float outerColor[4];
      premultiplied(innerColor, border.innerColor, alpha);
      premultiplied(outerColor, border.outerColor, alpha);
      wlr_scene_border_set_colors(border.node, innerColor, outerColor);
    }
    if (m_shadow.node != nullptr) {
      auto color = m_shadow.color;
      color[3] = std::clamp(color[3] * (builtInSlide ? alpha : rawAlpha * m_fadeMultiplier), 0.0F, 1.0F);
      wlr_scene_shadow_set_color(m_shadow.node, color.data());
    }
  }

  bool Server::CloseSnapshot::tickAnimations(double nowMsec) {
    if (m_held) {
      if (!m_heldSinceMsec) {
        m_heldSinceMsec = nowMsec;
      }
      m_held = nowMsec - *m_heldSinceMsec < kMaxCloseHoldMs;
      return m_held;
    }
    const bool movedAlpha = m_alpha.tick(nowMsec);
    const bool movedSlide = m_slide.tick(nowMsec);
    bindAnimationEffect(&m_tree->node, m_event, m_alpha, -1.0F, m_effect ? &*m_effect : nullptr, m_builtinFade);

    if (!movedAlpha && !movedSlide) {
      return false;
    }
    // The snapshot and its background blur need only one visibility walk.
    const SceneUpdateBatch batch(m_server->scene());
    applyOpacity();
    applyPresentation();
    if (m_blurBackground && m_output != nullptr) {
      m_output->markBlurBackgroundDirty();
    }
    return m_alpha.animating() || m_slide.animating();
  }

  void Server::registerAnimatable(Animatable* animatable) {
    if (animatable == nullptr) {
      return;
    }
    // Insert after every owner in an earlier or equal phase, so the registry
    // stays in phase order and registration order is preserved within a phase.
    const auto phase = animatable->animationPhase();
    const auto at = std::ranges::find_if(m_animatables, [phase](const Animatable* entry) {
      return entry->animationPhase() > phase;
    });
    m_animatables.insert(at, animatable);
  }

  void Server::unregisterAnimatable(Animatable* animatable) { std::erase(m_animatables, animatable); }

  bool Server::tickAnimations(double nowMsec) {
    UMBRIEL_ZONE("Server::tickAnimations");
    // Outputs tick at their own vblank instants, which interleave. Animation state is shared, so an earlier instant
    // than the last tick never moves it backwards.
    if (nowMsec <= m_lastAnimTickMsec) {
      return animationsActive();
    }
    m_lastAnimTickMsec = nowMsec;

    bool active = false;
    // Iterate a copy so a registration during the pass cannot invalidate the walk. Nothing unregisters mid-pass:
    // snapshots are reaped below rather than from their own tick, and no owner destroys another. The phase order is
    // what makes that hold, since finishing the overview calls focusView, which reorders the view registry after every
    // view has already ticked.
    m_animatablesScratch.assign(m_animatables.begin(), m_animatables.end());
    for (Animatable* owner : m_animatablesScratch) {
      active = owner->tickAnimations(nowMsec) || active;
    }

    // Reap finished fades and released holds after every animation owner has ticked.
    std::erase_if(m_closeSnapshots, [this](const std::unique_ptr<CloseSnapshot>& snap) {
      if (snap->hasActiveAnimations()) {
        return false;
      }
      if (Output* output = snap->windowCloseOutput()) {
        output->scheduleScratchRetirement();
      }
      unregisterAnimatable(snap.get());
      return true;
    });
    return active;
  }

  bool Server::animationsActive() const {
    return std::ranges::any_of(m_animatables, [](const Animatable* owner) { return owner->hasActiveAnimations(); });
  }

  bool Server::animationsActiveFor(const Output* output) const {
    if (output == nullptr) {
      return false;
    }
    return std::ranges::any_of(m_animatables, [output](const Animatable* owner) {
      return owner->hasActiveAnimations() && owner->animatesOn(output);
    });
  }

  bool Server::windowCloseAnimationActiveFor(const Output* output) const {
    if (output == nullptr) {
      return false;
    }
    return std::ranges::any_of(m_closeSnapshots, [output](const auto& snapshot) {
      return snapshot->windowCloseOutput() == output && snapshot->hasActiveAnimations();
    });
  }

  namespace {
    uint64_t monotonicClockMsec() {
      timespec now{};
      clock_gettime(CLOCK_MONOTONIC, &now);
      return static_cast<uint64_t>(now.tv_sec) * 1000 + static_cast<uint64_t>(now.tv_nsec) / 1'000'000;
    }
  } // namespace

  uint64_t Server::animationClockMsec() const {
    return static_cast<uint64_t>(animationFrameClockMsec(static_cast<double>(monotonicClockMsec())));
  }

  double Server::animationFrameClockMsec(double monotonicMsec) const {
#ifdef UMBRIEL_HARNESS
    if (m_frozenAnimationClockMsec) {
      return static_cast<double>(*m_frozenAnimationClockMsec);
    }
    return monotonicMsec + static_cast<double>(m_animationClockOffsetMsec);
#else
    return monotonicMsec;
#endif
  }

#ifdef UMBRIEL_HARNESS
  void Server::freezeAnimationClock() {
    if (!m_frozenAnimationClockMsec) {
      m_frozenAnimationClockMsec = animationClockMsec();
    }
    // The frozen instant may equal the last tick's; ticking it once more lets views re-sync their effects'
    // clockAdvancing on the next frame instead of skipping it as a repeat.
    m_lastAnimTickMsec = 0;
    for (const auto& output : m_outputs) {
      wlr_output_schedule_frame(output->wlr());
    }
  }

  bool Server::advanceAnimationClock(uint64_t ms) {
    if (!m_frozenAnimationClockMsec) {
      return false;
    }
    // An action taken while frozen may have left its arrange for the next frame; run it now so the motion it starts
    // belongs to this instant. Every frame since the freeze ticked the same instant, which the tick skips as a repeat,
    // so an animation that began meanwhile has no start time yet. Tick once more at that instant to give it one.
    for (const auto& output : m_outputs) {
      if (WorkspaceGroup* group = output->workspaceGroup()) {
        group->flushArrange();
      }
    }
    m_lastAnimTickMsec = 0;
    tickAnimations(static_cast<double>(*m_frozenAnimationClockMsec));
    *m_frozenAnimationClockMsec += ms;
    for (const auto& output : m_outputs) {
      wlr_output_schedule_frame(output->wlr());
    }
    return true;
  }

  void Server::resumeAnimationClock() {
    if (m_frozenAnimationClockMsec) {
      m_animationClockOffsetMsec =
          static_cast<int64_t>(*m_frozenAnimationClockMsec) - static_cast<int64_t>(monotonicClockMsec());
      m_frozenAnimationClockMsec.reset();
    }
    for (const auto& output : m_outputs) {
      wlr_output_schedule_frame(output->wlr());
    }
  }

  void Server::emitRendererLostForTest() { wl_signal_emit_mutable(&m_renderer->events.lost, nullptr); }

  bool Server::injectPlaneCursor(std::string_view spec, std::string* error) {
    std::istringstream stream{std::string(spec)};
    std::string name;
    double x = 0.0;
    double y = 0.0;
    int visible = 0;
    std::uint64_t image = 0;
    // Geometry and hotspot default to the 24x24 hotspot-0 cursor, so existing checks keep working unchanged.
    int width = 24;
    int height = 24;
    int hotspotX = 0;
    int hotspotY = 0;
    if (!(stream >> name >> x >> y >> visible >> image)) {
      *error = "plane-cursor needs '<output> <x> <y> <visible> <image> [width height hotspot_x hotspot_y]'";
      return false;
    }
    if (!(stream >> width >> height >> hotspotX >> hotspotY)) {
      width = 24;
      height = 24;
      hotspotX = 0;
      hotspotY = 0;
    }
    for (const auto& output : m_outputs) {
      if (name != output->wlr()->name) {
        continue;
      }
      output->setSyntheticPlaneCursorForTest(
          x, y, visible != 0, static_cast<std::uintptr_t>(image), width, height, hotspotX, hotspotY
      );
      wl_signal_emit_mutable(&output->wlr()->events.needs_frame, nullptr);
      return true;
    }
    *error = "no such output: " + name;
    return false;
  }
#endif

  bool Server::settled() const {
    if (std::ranges::any_of(m_animatables, [](const Animatable* owner) { return owner->hasActiveAnimations(); })) {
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
    for (const auto& output : m_outputs) {
      const WorkspaceGroup* group = output->workspaceGroup();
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
    return m_scratchpadManager == nullptr
        || std::ranges::none_of(m_scratchpadManager->workspaces(), [](const Workspace* workspace) {
             return workspace->arrangePending();
           });
  }

  CloseSnapshotId Server::animateCloseSnapshot(
      Output* output, wlr_scene_tree* tree, wlr_scene_tree* content, std::vector<BorderSnapshot> borders,
      const wlr_box& box, CloseSnapshotOverrides overrides, ShadowSnapshot shadow, const ChromeFrame& frame
  ) {
    if (!overrides.held && overrides.durationMs <= 0) {
      if (shadow.tree != nullptr) {
        wlr_scene_node_destroy(&shadow.tree->node);
      }
      wlr_scene_node_destroy(&tree->node);
      return kInvalidCloseSnapshot;
    }

    const CloseSnapshotId id = m_nextCloseSnapshotId++;
    auto snapshot = std::make_unique<CloseSnapshot>(
        *this, id, output, tree, content, std::move(borders), box, std::move(overrides), shadow, frame
    );
    registerAnimatable(snapshot.get());
    m_closeSnapshots.push_back(std::move(snapshot));
    return id;
  }

  void Server::presentCloseSnapshot(
      CloseSnapshotId id, int canvasX, int canvasY, bool visible, double fractionalOffsetX, double fractionalOffsetY
  ) {
    for (const auto& snapshot : m_closeSnapshots) {
      if (snapshot->id() == id) {
        snapshot->present(canvasX, canvasY, visible, fractionalOffsetX, fractionalOffsetY);
        return;
      }
    }
  }

  void Server::setCloseSnapshotFade(CloseSnapshotId id, float fade) {
    for (const auto& snapshot : m_closeSnapshots) {
      if (snapshot->id() == id) {
        snapshot->setPadFade(fade);
        return;
      }
    }
  }

  void Server::setCloseSnapshotFadeReference(CloseSnapshotId id, float reference) {
    for (const auto& snapshot : m_closeSnapshots) {
      if (snapshot->id() == id) {
        snapshot->setFadeReference(reference);
        return;
      }
    }
  }

  void Server::reparentCloseSnapshot(CloseSnapshotId id, wlr_scene_tree* parent) {
    if (parent == nullptr) {
      return;
    }
    for (const auto& snapshot : m_closeSnapshots) {
      if (snapshot->id() == id) {
        snapshot->reparent(parent);
        return;
      }
    }
  }

  void Server::releaseCloseSnapshot(CloseSnapshotId id) {
    for (const auto& snapshot : m_closeSnapshots) {
      if (snapshot->id() == id) {
        snapshot->release();
        return;
      }
    }
  }

  bool Server::closeSnapshotAlive(CloseSnapshotId id) const {
    return std::ranges::any_of(m_closeSnapshots, [id](const std::unique_ptr<CloseSnapshot>& snapshot) {
      return snapshot->id() == id;
    });
  }

  bool Server::closeSnapshotHeld(CloseSnapshotId id) const {
    return std::ranges::any_of(m_closeSnapshots, [id](const std::unique_ptr<CloseSnapshot>& snapshot) {
      return snapshot->id() == id && snapshot->held();
    });
  }

  uint64_t Server::uptimeMs() const {
    const auto diff = std::chrono::steady_clock::now() - m_startTime;
    return std::chrono::duration_cast<std::chrono::milliseconds>(diff).count();
  }
} // namespace umbriel
