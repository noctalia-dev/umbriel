#include "server/screenshot_protocol.h"

#include "config/config.h"
#include "config/keybind_parse.h"
#include "server/screenshot.h"
#include "server/server.h"
#include "umbriel-screen-capture-v1-server-protocol.h"
#include "view/view.h"
#include "wlr.h"

#include <array>
#include <cstdint>
#include <new>
#include <string>
#include <unistd.h>
#include <utility>
#include <wlr/types/wlr_ext_foreign_toplevel_list_v1.h>

namespace umbriel {
  namespace {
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
              if (modifier > UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_REGION_MODIFIER_SPACE
                  || border < 0
                  || border > wl_fixed_from_int(20)
                  || opacity < 0
                  || opacity > wl_fixed_from_int(1)
                  || hint > 1
                  || dimensions > 1) {
                umbriel_screen_capture_manager_v1_send_failed(resource, serial);
                return;
              }
              const RegionOptions region{
                  static_cast<RegionModifier>(modifier), static_cast<float>(wl_fixed_to_double(border)),
                  static_cast<float>(wl_fixed_to_double(opacity)), hint != 0, dimensions != 0
              };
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
    if (self.m_requester == resource) {
      self.m_requester = nullptr;
      self.m_owner->cancelRequest();
    }
    delete &state;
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
    bind.payload = ScreenshotArg{.output = output, .pipe = {}};
    const Request options{kTargets[kind].mode, window, confirm != 0, freeze != 0, x, y, width, height, region};
    std::string error;
    if (!self.m_owner->capture(*self.m_server, bind, &error, &options)) {
      umbriel_screen_capture_manager_v1_send_failed(resource, serial);
      return;
    }
    self.m_requester = resource;
    self.m_serial = serial;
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
