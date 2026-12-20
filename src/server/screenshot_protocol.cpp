#include "server/screenshot_protocol.h"

#include "config/keybind_parse.h"
#include "server/screenshot.h"
#include "server/server.h"
#include "umbriel-screenshot-v2-server-protocol.h"
#include "wlr.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <new>
#include <string>
#include <unistd.h>
#include <utility>

namespace umbriel {
  namespace {
    constexpr std::array kActions{
        KeybindAction::ScreenshotOutput, KeybindAction::ScreenshotAll, KeybindAction::ScreenshotWindow,
        KeybindAction::ScreenshotRegion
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
    wl_global_create(server.display(), &umbriel_screenshot_manager_v2_interface, 1, this, bind);
  }

  void ScreenshotProtocol::bind(wl_client* client, void* data, uint32_t version, uint32_t id) {
    static constexpr struct umbriel_screenshot_manager_v2_interface impl{
        .destroy = [](wl_client*, wl_resource* resource) { wl_resource_destroy(resource); },
        .capture = request,
        .release = [](wl_client*, wl_resource* resource) { binding(resource).outstanding = false; },
    };
    auto* resource = wl_resource_create(client, &umbriel_screenshot_manager_v2_interface, version, id);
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
      self.m_owner->cancel();
    }
    delete &state;
  }

  void ScreenshotProtocol::request(
      wl_client* client, wl_resource* resource, uint32_t serial, uint32_t kind, const char* output, uint32_t confirm,
      uint32_t freeze, int32_t x, int32_t y, int32_t width, int32_t height
  ) {
    auto& state = binding(resource);
    auto& self = state.protocol;
    if (!visible(*self.m_server, client)
        || state.outstanding
        || self.m_requester
        || serial == 0
        || confirm > 1
        || freeze > 1
        || kind >= kActions.size()
        || (*output != '\0' && kind != UMBRIEL_SCREENSHOT_MANAGER_V2_KIND_OUTPUT)) {
      umbriel_screenshot_manager_v2_send_failed(resource, serial);
      return;
    }
    Keybind bind;
    bind.action = kActions[kind];
    bind.payload = ScreenshotArg{.output = output, .pipe = {}};
    const Request options{confirm != 0, freeze != 0, x, y, width, height};
    std::string error;
    if (!self.m_owner->capture(*self.m_server, bind, &error, &options)) {
      umbriel_screenshot_manager_v2_send_failed(resource, serial);
      return;
    }
    self.m_requester = resource;
    self.m_serial = serial;
  }

  void ScreenshotProtocol::region(const wlr_box& box) const {
    if (m_requester && !wlr_box_empty(&box)) {
      umbriel_screenshot_manager_v2_send_region(m_requester, m_serial, box.x, box.y, box.width, box.height);
    }
  }

  void ScreenshotProtocol::image(KeybindAction action, int fd, int width, int height, const Pointer& cursor) {
    auto* target = std::exchange(m_requester, nullptr);
    if (!target) {
      return;
    }
    const auto kind = std::ranges::find(kActions, action) - kActions.begin();
    binding(target).outstanding = true;
    if (cursor.fd >= 0) {
      umbriel_screenshot_manager_v2_send_image_with_cursor(
          target, m_serial, static_cast<uint32_t>(kind), fd, width, height, cursor.fd, cursor.x, cursor.y, cursor.width,
          cursor.height
      );
    } else {
      umbriel_screenshot_manager_v2_send_image(target, m_serial, static_cast<uint32_t>(kind), fd, width, height);
    }
  }

  void ScreenshotProtocol::cancelled() {
    if (auto* target = std::exchange(m_requester, nullptr)) {
      umbriel_screenshot_manager_v2_send_cancelled(target, m_serial);
    }
  }

  void ScreenshotProtocol::failed() {
    if (auto* target = std::exchange(m_requester, nullptr)) {
      umbriel_screenshot_manager_v2_send_failed(target, m_serial);
    }
  }
} // namespace umbriel
