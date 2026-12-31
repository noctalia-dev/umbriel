#include "server/client_policy.h"

#include "config/config.h"
#include "config/resolve_rules.h"
#include "server/screenshot_protocol.h"
#include "wlr.h"

#include <algorithm>
#include <array>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace umbriel {

  namespace {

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

  } // namespace

  ClientPolicy::ClientPolicy(wl_display* display, AdmitsGlobal advertiseOutputManager)
      : m_display(display), m_securityContexts(wlr_security_context_manager_v1_create(display)),
        m_advertiseOutputManager(std::move(advertiseOutputManager)) {
    if (m_securityContexts == nullptr) {
      throw std::runtime_error("failed to create security-context manager");
    }
    m_clientCreated.notify = onClientCreated;
    wl_display_add_client_created_listener(m_display, &m_clientCreated);
    wl_display_set_global_filter(m_display, filterGlobal, this);
  }

  ClientPolicy::~ClientPolicy() {
    wl_display_set_global_filter(m_display, nullptr, nullptr);
    wl_list_remove(&m_clientCreated.link);
  }

  void ClientPolicy::restrictToGreeter() {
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
  }

  const wlr_security_context_v1_state* ClientPolicy::securityContext(const wl_client* client) const {
    return wlr_security_context_manager_v1_lookup_client(m_securityContexts, client);
  }

  bool ClientPolicy::filterGlobal(const wl_client* client, const wl_global* global, void* data) {
    auto* self = static_cast<ClientPolicy*>(data);
    const wl_interface* interface = wl_global_get_interface(global);
    if (interface == nullptr) {
      return true;
    }
    const std::string_view interfaceName(interface->name);
    ClientGlobalPolicy* policy = clientGlobalPolicy(client);
    if (interfaceName == "umbriel_screen_capture_manager_v1" || interfaceName == "umbriel_screenshot_handler_v1") {
      if (!policy->advertiseScreenshots.has_value()) {
        policy->advertiseScreenshots = ScreenshotProtocol::admits(client, self->securityContext(client));
      }
      return *policy->advertiseScreenshots;
    }
    if (const wlr_security_context_v1_state* context = self->securityContext(client);
        context != nullptr && !isAllowedSecurityContextGlobal(interfaceName)) {
      // Nested contexts stay blocked unconditionally: per-app grants are only
      // trustworthy while labels originate from unrestricted clients.
      if (interfaceName == "wp_security_context_manager_v1") {
        return false;
      }
      if (!policy->securityContextGlobals) {
        policy->securityContextGlobals = securityContextRuleGlobals(config(), context->sandbox_engine, context->app_id);
      }
      if (std::ranges::find(*policy->securityContextGlobals, interfaceName) == policy->securityContextGlobals->end()) {
        return false;
      }
    }
    if (interfaceName == "zwp_primary_selection_device_manager_v1") {
      return policy->advertisePrimarySelection;
    }
    if (interfaceName == "zxdg_decoration_manager_v1" || interfaceName == "org_kde_kwin_server_decoration_manager") {
      return policy->advertiseDecorationManagers;
    }
    if (interfaceName == "zxdg_output_manager_v1") {
      return self->m_advertiseOutputManager(client, global);
    }
    return true;
  }

} // namespace umbriel
