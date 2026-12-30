#include "server/screenshot_protocol.h"

#include "config/config.h"
#include "config/keybind_parse.h"
#include "core/log.h"
#include "server/screenshot.h"
#include "server/server.h"
#include "umbriel-screen-capture-v1-server-protocol.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <new>
#include <ranges>
#include <string>
#include <unistd.h>
#include <utility>
#include <variant>
#include <wlr/types/wlr_ext_foreign_toplevel_list_v1.h>

namespace umbriel {
  namespace {
    constexpr Logger kLog("screenshot");
    constexpr uint32_t kHandlerSerials = 0x80000000U;

    struct Target {
      KeybindAction action;
      ScreenshotProtocol::Mode mode = ScreenshotProtocol::Mode::Image;
    };
    constexpr std::array kTargets{
        Target{KeybindAction::ScreenshotOutput},
        Target{KeybindAction::ScreenshotAll},
        Target{KeybindAction::ScreenshotWindow},
        Target{KeybindAction::ScreenshotRegion},
        Target{KeybindAction::ScreenshotAll, ScreenshotProtocol::Mode::PickOutput},
        Target{KeybindAction::ScreenshotAll, ScreenshotProtocol::Mode::Outputs},
        Target{KeybindAction::ScreenshotAll, ScreenshotProtocol::Mode::PickColor},
    };

    struct Binding {
      ScreenshotProtocol& protocol;
      bool outstanding = false;
    };

    Binding& binding(wl_resource* resource) { return *static_cast<Binding*>(wl_resource_get_user_data(resource)); }

    std::optional<ScreenshotProtocol::RegionOptions>
    regionOptions(uint32_t modifier, wl_fixed_t border, wl_fixed_t opacity, uint32_t hint, uint32_t dimensions) {
      if (modifier > UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_REGION_MODIFIER_SPACE
          || border < 0
          || border > wl_fixed_from_int(20)
          || opacity < 0
          || opacity > wl_fixed_from_int(1)
          || hint > 1
          || dimensions > 1) {
        return std::nullopt;
      }
      return ScreenshotProtocol::RegionOptions{
          static_cast<RegionModifier>(modifier), static_cast<float>(wl_fixed_to_double(border)),
          static_cast<float>(wl_fixed_to_double(opacity)), hint != 0, dimensions != 0
      };
    }

    pid_t clientPid(const wl_client* client) {
      pid_t pid{};
      wl_client_get_credentials(client, &pid, nullptr, nullptr);
      return pid;
    }
  } // namespace

  bool ScreenshotProtocol::visible(Server& server, const wl_client* client) {
    pid_t pid{};
    uid_t uid{};
    wl_client_get_credentials(client, &pid, &uid, nullptr);
    return pid > 0 && uid == getuid() && server.clientSecurityContext(client) == nullptr;
  }

  void ScreenshotProtocol::initialize(Server& server, Screenshots& owner) {
    m_owner = &owner;
    m_server = &server;
    wl_global_create(server.display(), &umbriel_screen_capture_manager_v1_interface, 2, this, bind);
    wl_global_create(server.display(), &umbriel_screenshot_handler_v1_interface, 2, this, bindHandler);
  }

  void ScreenshotProtocol::bind(wl_client* client, void* data, uint32_t version, uint32_t id) {
    static constexpr struct umbriel_screen_capture_manager_v1_interface impl{
        .destroy = [](wl_client*, wl_resource* resource) { wl_resource_destroy(resource); },
        .capture =
            [](wl_client* client, wl_resource* resource, uint32_t serial, uint32_t kind, const char* output,
               wl_resource* toplevel, uint32_t confirm, uint32_t freeze, int32_t x, int32_t y, int32_t width,
               int32_t height) {
              request(client, resource, serial, kind, output, toplevel, confirm, freeze, x, y, width, height);
            },
        .release = [](wl_client*, wl_resource* resource) { binding(resource).outstanding = false; },
        .capture_region =
            [](wl_client* client, wl_resource* resource, uint32_t serial, uint32_t confirm, uint32_t freeze, int32_t x,
               int32_t y, int32_t width, int32_t height, uint32_t modifier, wl_fixed_t border, wl_fixed_t opacity,
               uint32_t hint, uint32_t dimensions) {
              const auto region = regionOptions(modifier, border, opacity, hint, dimensions);
              if (!region) {
                umbriel_screen_capture_manager_v1_send_failed(resource, serial);
                return;
              }
              request(
                  client, resource, serial, UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_REGION, "", nullptr, confirm, freeze,
                  x, y, width, height, region
              );
            },
    };
    auto* resource = wl_resource_create(client, &umbriel_screen_capture_manager_v1_interface, version, id);
    if (!resource) {
      wl_client_post_no_memory(client);
      return;
    }
    auto* state = new (std::nothrow) Binding{*static_cast<ScreenshotProtocol*>(data)};
    if (!state) {
      wl_resource_destroy(resource);
      wl_client_post_no_memory(client);
      return;
    }
    wl_resource_set_implementation(resource, &impl, state, disconnect);
  }

  void ScreenshotProtocol::disconnect(wl_resource* resource) {
    auto& state = binding(resource);
    auto& self = state.protocol;
    if (self.m_target == resource) {
      self.m_target = nullptr;
    }
    if (self.m_requester == resource) {
      self.releaseRequester();
    }
    delete &state;
  }

  void ScreenshotProtocol::releaseRequester() {
    m_requester = nullptr;
    m_owner->cancelRequest();
  }

  void ScreenshotProtocol::bindHandler(wl_client* client, void* data, uint32_t version, uint32_t id) {
    static constexpr struct umbriel_screenshot_handler_v1_interface impl{
        .destroy = [](wl_client*, wl_resource* resource) { wl_resource_destroy(resource); },
        .set_options =
            [](wl_client*, wl_resource* resource, wl_resource* manager, uint32_t confirm, uint32_t freeze, int32_t x,
               int32_t y, int32_t width, int32_t height, uint32_t modifier, wl_fixed_t border, wl_fixed_t opacity,
               uint32_t hint, uint32_t dimensions) {
              auto* self = static_cast<ScreenshotProtocol*>(wl_resource_get_user_data(resource));
              if (!self) {
                return;
              }
              const auto region = regionOptions(modifier, border, opacity, hint, dimensions);
              if (!region || confirm > 1 || freeze > 1) {
                kLog.warn("ignoring invalid options from the screenshot handler");
                return;
              }
              self->m_handlerOptions = {Mode::Image, nullptr, confirm != 0, freeze != 0, x, y, width, height, region};
              self->m_target = manager;
            },
        .set_remember_region =
            [](wl_client*, wl_resource* resource, uint32_t enabled) {
              if (auto* self = static_cast<ScreenshotProtocol*>(wl_resource_get_user_data(resource))) {
                self->m_handlerRemembers = enabled != 0;
              }
            },
    };
    auto* resource =
        wl_resource_create(client, &umbriel_screenshot_handler_v1_interface, static_cast<int>(version), id);
    if (!resource) {
      wl_client_post_no_memory(client);
      return;
    }
    auto& self = *static_cast<ScreenshotProtocol*>(data);
    if (self.m_handler || !visible(*self.m_server, client)) {
      kLog.warn("refused screenshot handler from pid {}", clientPid(client));
      wl_resource_set_implementation(resource, &impl, nullptr, nullptr);
      umbriel_screenshot_handler_v1_send_unavailable(resource);
      return;
    }
    kLog.info("pid {} handles screenshot actions", clientPid(client));
    self.m_handler = resource;
    self.m_handlerRemembers = true;
    wl_resource_set_implementation(resource, &impl, data, [](wl_resource* target) {
      auto& protocol = *static_cast<ScreenshotProtocol*>(wl_resource_get_user_data(target));
      protocol.m_handler = nullptr;
      protocol.m_target = nullptr;
      if (protocol.m_requester && protocol.m_handlerRequest) {
        protocol.releaseRequester();
      }
    });
  }

  bool ScreenshotProtocol::reject(std::string* error, std::string_view reason) {
    if (error != nullptr) {
      *error = reason;
    } else {
      kLog.warn("{}", reason);
    }
    return false;
  }

  bool ScreenshotProtocol::captureForHandler(const Keybind& bind, std::string* error) {
    if (m_requester || binding(m_target).outstanding) {
      return reject(error, "a screenshot is already in progress");
    }
    const auto& arg = std::get<ScreenshotArg>(bind.payload);
    const auto optionSpec = [](const ScreenshotArg::Option& given) -> const ScreenshotOptionSpec& {
      return screenshotOptionSpecs()[static_cast<size_t>(given.option)];
    };
    const auto forwarded = [&](const ScreenshotArg::Option& given) {
      return optionSpec(given).scope != ScreenshotOptionSpec::Scope::Capture;
    };
    if (wl_resource_get_version(m_handler) < UMBRIEL_SCREENSHOT_HANDLER_V1_OPTION_SINCE_VERSION
        && (arg.pick || std::ranges::any_of(arg.options, forwarded))) {
      return reject(error, "the running shell does not support screenshot options");
    }
    // The action's options apply to this capture only.
    Request options = m_handlerOptions;
    options.mode = arg.pick ? Mode::PickOutput : Mode::Image;
    options.confirm = arg.enabled(ScreenshotOption::ConfirmRegion, options.confirm);
    options.freeze = arg.enabled(ScreenshotOption::FreezeScreen, options.freeze);
    if (!arg.enabled(ScreenshotOption::RememberLastRegion, m_handlerRemembers)) {
      options.width = options.height = 0;
    }
    const auto* const kind = std::ranges::find_if(kTargets, [&](const Target& target) {
      return target.mode == options.mode && (arg.pick || target.action == bind.action);
    });
    if (!m_owner->capture(*m_server, bind, error, &options)) {
      return false;
    }
    for (const auto& given : arg.options | std::views::filter(forwarded)) {
      umbriel_screenshot_handler_v1_send_option(
          m_handler, std::string(optionSpec(given).name).c_str(), given.value.c_str()
      );
    }
    m_requester = m_target;
    m_handlerRequest = true;
    m_handlerSerial = (m_handlerSerial + 1) & ~kHandlerSerials;
    m_serial = m_handlerSerial | kHandlerSerials;
    umbriel_screenshot_handler_v1_send_started(
        m_handler, m_serial, static_cast<uint32_t>(kind - kTargets.begin()), m_server->sessionState().hidden() ? 1 : 0
    );
    return true;
  }

  void ScreenshotProtocol::request(
      wl_client* client, wl_resource* resource, uint32_t serial, uint32_t kind, const char* output,
      wl_resource* toplevel, uint32_t confirm, uint32_t freeze, int32_t x, int32_t y, int32_t width, int32_t height,
      std::optional<RegionOptions> region
  ) {
    auto& state = binding(resource);
    auto& self = state.protocol;
    if (!visible(*self.m_server, client)
        || state.outstanding
        || self.m_requester
        || serial == 0
        || confirm > 1
        || freeze > 1
        || kind >= kTargets.size()
        || (toplevel && kind != UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_WINDOW)
        || (*output != '\0' && kind != UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_OUTPUT)) {
      umbriel_screen_capture_manager_v1_send_failed(resource, serial);
      return;
    }
    View* window = nullptr;
    if (toplevel) {
      auto* handle = wlr_ext_foreign_toplevel_handle_v1_from_resource(toplevel);
      window = handle ? static_cast<View*>(handle->data) : nullptr;
      if (!window || window->extForeignHandle() != handle) {
        umbriel_screen_capture_manager_v1_send_failed(resource, serial);
        return;
      }
    }
    Keybind bind;
    bind.action = kTargets[kind].action;
    ScreenshotArg arg;
    arg.output = output;
    bind.payload = std::move(arg);
    const Request options{kTargets[kind].mode, window, confirm != 0, freeze != 0, x, y, width, height, region};
    std::string error;
    if (!self.m_owner->capture(*self.m_server, bind, &error, &options)) {
      umbriel_screen_capture_manager_v1_send_failed(resource, serial);
      return;
    }
    self.m_requester = resource;
    self.m_serial = serial;
    self.m_handlerRequest = false;
  }

  void ScreenshotProtocol::region(const wlr_box& box) const {
    if (m_requester && !wlr_box_empty(&box)) {
      umbriel_screen_capture_manager_v1_send_region(m_requester, m_serial, box.x, box.y, box.width, box.height);
    }
  }

  void ScreenshotProtocol::image(int fd, std::span<const Frame> frames, const Pointer& cursor, Action action) {
    auto* target = std::exchange(m_requester, nullptr);
    if (!target) {
      return;
    }
    binding(target).outstanding = true;
    for (size_t i = 0; i < frames.size(); ++i) {
      const auto& frame = frames[i];
      umbriel_screen_capture_manager_v1_send_frame(target, m_serial, frame.output.c_str(), frame.width, frame.height);
      if (cursor.fd >= 0 && cursor.frame == i) {
        umbriel_screen_capture_manager_v1_send_cursor(
            target, m_serial, cursor.fd, cursor.x, cursor.y, cursor.width, cursor.height
        );
      }
    }
    umbriel_screen_capture_manager_v1_send_ready(target, m_serial, fd, static_cast<uint32_t>(action));
  }

  void ScreenshotProtocol::color(uint32_t rgb) {
    if (auto* target = std::exchange(m_requester, nullptr)) {
      umbriel_screen_capture_manager_v1_send_color(target, m_serial, rgb);
    }
  }

  void ScreenshotProtocol::cancelled() {
    if (auto* target = std::exchange(m_requester, nullptr)) {
      umbriel_screen_capture_manager_v1_send_cancelled(target, m_serial);
    }
  }

  void ScreenshotProtocol::failed() {
    if (auto* target = std::exchange(m_requester, nullptr)) {
      umbriel_screen_capture_manager_v1_send_failed(target, m_serial);
    }
  }
} // namespace umbriel
