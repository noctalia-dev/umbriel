#include "server/screenshot_protocol.h"

#include "config/capture.h"
#include "config/keybind.h"
#include "core/log.h"
#include "server/screenshot_capture.h"
#include "umbriel-screen-capture-v1-server-protocol.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <cstdint>
#include <new>
#include <ranges>
#include <string>
#include <unistd.h>
#include <utility>
#include <wlr/types/wlr_ext_foreign_toplevel_list_v1.h>

namespace umbriel {
  namespace {
    constexpr Logger kLog("screenshot");
    constexpr uint32_t kHandlerSerials = 0x80000000U;

    static_assert(
        static_cast<uint32_t>(ScreenshotTarget::Output) == UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_OUTPUT
        && static_cast<uint32_t>(ScreenshotTarget::Desktop) == UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_DESKTOP
        && static_cast<uint32_t>(ScreenshotTarget::Window) == UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_WINDOW
        && static_cast<uint32_t>(ScreenshotTarget::Region) == UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_REGION
        && static_cast<uint32_t>(ScreenshotTarget::PickOutput) == UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_PICK_OUTPUT
        && static_cast<uint32_t>(ScreenshotTarget::Outputs) == UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_OUTPUTS
        && static_cast<uint32_t>(ScreenshotTarget::PickColor) == UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_PICK_COLOR
        && kScreenshotTargetCount == UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_PICK_COLOR + 1
    );

    struct Binding {
      ScreenshotProtocol& protocol;
      bool outstanding = false;
    };

    Binding& binding(wl_resource* resource) { return *static_cast<Binding*>(wl_resource_get_user_data(resource)); }

    std::optional<RegionOptions>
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
      return RegionOptions{
          .modifier = static_cast<RegionModifier>(modifier),
          .style = {
              .borderWidth = static_cast<float>(wl_fixed_to_double(border)),
              .dimOpacity = static_cast<float>(wl_fixed_to_double(opacity)),
              .showHint = hint != 0,
              .showDimensions = dimensions != 0
          },
      };
    }

    // The part every request and the handler's options share. Empty when a flag or the region options are invalid.
    std::optional<ScreenshotRequest> clientRequest(
        ScreenshotTarget target, uint32_t confirm, uint32_t freeze, const wlr_box& area,
        const std::optional<RegionOptions>& region
    ) {
      if (!region || confirm > 1 || freeze > 1) {
        return std::nullopt;
      }
      return ScreenshotRequest{
          .target = target,
          .output = {},
          .freeze = freeze != 0,
          .confirm = confirm != 0,
          .region = *region,
          .area = area,
          .destination = ScreenshotToClient{},
      };
    }

    // The first version has no region options: direct dragging, and the hints the compositor uses.
    RegionOptions defaultRegionOptions() {
      const auto& settings = config().screenshot;
      return {
          .modifier = RegionModifier::None,
          .style = {.showHint = settings.showRegionHint, .showDimensions = settings.showRegionDimensions},
      };
    }

    // The window a client names, null when it is gone.
    View* toplevelView(wl_resource* toplevel) {
      auto* handle = wlr_ext_foreign_toplevel_handle_v1_from_resource(toplevel);
      auto* view = handle ? static_cast<View*>(handle->data) : nullptr;
      return view != nullptr && view->foreign().extHandle() == handle ? view : nullptr;
    }

    const ScreenshotOptionSpec& optionSpec(const ScreenshotArg::Option& given) {
      return screenshotOptionSpecs()[static_cast<size_t>(given.option)];
    }

    // Options the capture itself does not use are the shell's to apply.
    bool forwarded(const ScreenshotArg::Option& given) {
      return optionSpec(given).scope != ScreenshotOptionSpec::Scope::Capture;
    }

    pid_t clientPid(const wl_client* client) {
      pid_t pid{};
      wl_client_get_credentials(client, &pid, nullptr, nullptr);
      return pid;
    }
  } // namespace

  bool ScreenshotProtocol::admits(const wl_client* client, const wlr_security_context_v1_state* context) {
    pid_t pid{};
    uid_t uid{};
    wl_client_get_credentials(client, &pid, &uid, nullptr);
    return pid > 0 && uid == getuid() && context == nullptr;
  }

  ScreenshotProtocol::ScreenshotProtocol(wl_display* display, Hooks hooks) : m_hooks(std::move(hooks)) {
    wl_global_create(display, &umbriel_screen_capture_manager_v1_interface, 2, this, bind);
    wl_global_create(display, &umbriel_screenshot_handler_v1_interface, 2, this, bindHandler);
  }

  void ScreenshotProtocol::bind(wl_client* client, void* data, uint32_t version, uint32_t id) {
    static constexpr struct umbriel_screen_capture_manager_v1_interface impl{
        .destroy = [](wl_client*, wl_resource* resource) { wl_resource_destroy(resource); },
        .capture =
            [](wl_client*, wl_resource* resource, uint32_t serial, uint32_t kind, const char* output,
               wl_resource* toplevel, uint32_t confirm, uint32_t freeze, int32_t x, int32_t y, int32_t width,
               int32_t height) {
              const auto target = static_cast<ScreenshotTarget>(kind);
              const bool named = *output != '\0';
              View* window = toplevel ? toplevelView(toplevel) : nullptr;
              if (kind >= kScreenshotTargetCount
                  || (toplevel && (target != ScreenshotTarget::Window || !window))
                  || (named && target != ScreenshotTarget::Output)) {
                request(resource, serial, std::nullopt);
                return;
              }
              auto asked = clientRequest(target, confirm, freeze, {x, y, width, height}, defaultRegionOptions());
              if (asked) {
                asked->output = output;
                asked->window = window;
              }
              request(resource, serial, asked);
            },
        .release = [](wl_client*, wl_resource* resource) { binding(resource).outstanding = false; },
        .capture_region =
            [](wl_client*, wl_resource* resource, uint32_t serial, uint32_t confirm, uint32_t freeze, int32_t x,
               int32_t y, int32_t width, int32_t height, uint32_t modifier, wl_fixed_t border, wl_fixed_t opacity,
               uint32_t hint, uint32_t dimensions) {
              request(
                  resource, serial,
                  clientRequest(
                      ScreenshotTarget::Region, confirm, freeze, {x, y, width, height},
                      regionOptions(modifier, border, opacity, hint, dimensions)
                  )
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
    m_hooks.abandoned();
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
              auto options = clientRequest(
                  ScreenshotTarget::Region, confirm, freeze, {x, y, width, height},
                  regionOptions(modifier, border, opacity, hint, dimensions)
              );
              if (!options) {
                kLog.warn("ignoring invalid options from the screenshot handler");
                return;
              }
              self->m_handlerOptions = *std::move(options);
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
    if (self.m_handler || !self.m_hooks.admits(client)) {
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

  std::optional<ScreenshotRequest>
  ScreenshotProtocol::handlerRequest(ScreenshotTarget target, const ScreenshotArg& arg, std::string* error) const {
    if (m_requester || binding(m_target).outstanding) {
      reject(error, "a screenshot is already in progress");
      return std::nullopt;
    }
    if (wl_resource_get_version(m_handler) < UMBRIEL_SCREENSHOT_HANDLER_V1_OPTION_SINCE_VERSION
        && (target == ScreenshotTarget::PickOutput || std::ranges::any_of(arg.options, forwarded))) {
      reject(error, "the running shell does not support screenshot options");
      return std::nullopt;
    }
    // The action's options apply to this capture only.
    ScreenshotRequest options = m_handlerOptions;
    options.target = target;
    options.output = arg.output;
    options.confirm = arg.enabled(ScreenshotOption::ConfirmRegion, options.confirm);
    options.freeze = arg.enabled(ScreenshotOption::FreezeScreen, options.freeze);
    if (!arg.enabled(ScreenshotOption::RememberLastRegion, m_handlerRemembers)) {
      options.area.width = options.area.height = 0;
    }
    return options;
  }

  void ScreenshotProtocol::handlerStarted(ScreenshotTarget target, const ScreenshotArg& arg, bool locked) {
    for (const auto& given : arg.options | std::views::filter(forwarded)) {
      umbriel_screenshot_handler_v1_send_option(
          m_handler, std::string(optionSpec(given).name).c_str(), given.value.c_str()
      );
    }
    m_requester = m_target;
    m_handlerRequest = true;
    m_handlerSerial = (m_handlerSerial + 1) & ~kHandlerSerials;
    m_serial = m_handlerSerial | kHandlerSerials;
    umbriel_screenshot_handler_v1_send_started(m_handler, m_serial, static_cast<uint32_t>(target), locked ? 1 : 0);
  }

  void
  ScreenshotProtocol::request(wl_resource* resource, uint32_t serial, const std::optional<ScreenshotRequest>& request) {
    auto& state = binding(resource);
    auto& self = state.protocol;
    if (!request
        || !self.m_hooks.admits(wl_resource_get_client(resource))
        || state.outstanding
        || self.m_requester
        || serial == 0
        || !self.m_hooks.capture(*request)) {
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

  void ScreenshotProtocol::image(
      int fd, std::span<const ScreenshotImageSize> images, const ScreenshotPointer& cursor, SelectionAction action
  ) {
    auto* target = std::exchange(m_requester, nullptr);
    if (!target) {
      return;
    }
    binding(target).outstanding = true;
    for (size_t i = 0; i < images.size(); ++i) {
      const auto& image = images[i];
      umbriel_screen_capture_manager_v1_send_frame(target, m_serial, image.output.c_str(), image.width, image.height);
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
