#include "server/screenshot_protocol.h"

#include "config/keybind_parse.h"
#include "core/process.h"
#include "server/screenshot.h"
#include "server/server.h"
#include "umbriel-screenshot-v1-server-protocol.h"
#include "wlr.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <unistd.h>

namespace umbriel {
  namespace {
    constexpr std::array kActions{
        KeybindAction::ScreenshotOutput, KeybindAction::ScreenshotAll, KeybindAction::ScreenshotWindow,
        KeybindAction::ScreenshotRegion
    };

    bool authorized(Server& server, wl_client* client) {
      if (server.clientSecurityContext(client) != nullptr) {
        return false;
      }
      pid_t pid{};
      uid_t uid{};
      wl_client_get_credentials(client, &pid, &uid, nullptr);
      if (uid != getuid() || pid <= 0) {
        return false;
      }
      const auto path = resolveExecutable("noctalia");
      if (path.empty()) {
        return false;
      }
      std::error_code error;
      const auto peer = std::filesystem::path("/proc") / std::to_string(pid) / "exe";
      if (std::filesystem::equivalent(peer, path, error)) {
        return true;
      }
      // Package wrappers exec the adjacent hidden binary. Resolve any
      // profile symlinks before checking that binary's identity too.
      const auto resolved = std::filesystem::canonical(path, error);
      if (error) {
        return false;
      }
      const auto wrapped = resolved.parent_path() / ("." + resolved.filename().string() + "-wrapped");
      return std::filesystem::equivalent(peer, wrapped, error);
    }
  } // namespace

  bool ScreenshotProtocol::visible(Server& server, const wl_client* client) {
    return authorized(server, const_cast<wl_client*>(client));
  }

  void ScreenshotProtocol::initialize(Server& server, Screenshots& owner) {
    m_owner = &owner;
    m_server = &server;
    wl_global_create(server.display(), &umbriel_screenshot_manager_v1_interface, 3, this, bind);
  }

  void ScreenshotProtocol::bind(wl_client* client, void* data, uint32_t version, uint32_t id) {
    static constexpr struct umbriel_screenshot_manager_v1_interface impl{
        .destroy = [](wl_client*, wl_resource* resource) { wl_resource_destroy(resource); },
        .capture = [](wl_client*, wl_resource* resource, uint32_t serial, uint32_t kind, const char* output,
                      uint32_t confirm) { request(resource, serial, kind, output, confirm, true); },
        .release =
            [](wl_client*, wl_resource* resource) {
              auto* self = static_cast<ScreenshotProtocol*>(wl_resource_get_user_data(resource));
              if (self->m_receiver == resource) {
                self->m_outstanding = false;
              }
            },
        .set_freeze_screen =
            [](wl_client*, wl_resource* resource, uint32_t freeze) {
              auto* self = static_cast<ScreenshotProtocol*>(wl_resource_get_user_data(resource));
              if (resource == self->m_receiver && freeze <= 1) {
                self->m_freezeScreen = freeze != 0;
              }
            },
        .capture_live_region =
            [](wl_client*, wl_resource* resource, uint32_t serial, uint32_t confirm) {
              request(resource, serial, UMBRIEL_SCREENSHOT_MANAGER_V1_KIND_REGION, "", confirm, false);
            },
    };
    auto* resource = wl_resource_create(client, &umbriel_screenshot_manager_v1_interface, version, id);
    if (!resource) {
      wl_client_post_no_memory(client);
      return;
    }
    wl_resource_set_implementation(resource, &impl, data, disconnect);
    auto* self = static_cast<ScreenshotProtocol*>(data);
    if (!self->m_receiver && authorized(*self->m_server, client)) {
      self->m_receiver = resource;
      umbriel_screenshot_manager_v1_send_enabled(resource);
    }
  }

  bool ScreenshotProtocol::available() const {
    return m_receiver && authorized(*m_server, wl_resource_get_client(m_receiver));
  }

  void ScreenshotProtocol::disconnect(wl_resource* resource) {
    auto* self = static_cast<ScreenshotProtocol*>(wl_resource_get_user_data(resource));
    if (self->m_receiver == resource) {
      self->m_receiver = nullptr;
      self->m_freezeScreen = true;
      self->m_outstanding = false;
      self->m_owner->receiverDisconnected();
    }
  }

  void ScreenshotProtocol::request(
      wl_resource* resource, uint32_t serial, uint32_t kind, const char* output, uint32_t confirm, bool freeze
  ) {
    auto* self = static_cast<ScreenshotProtocol*>(wl_resource_get_user_data(resource));
    if (resource != self->m_receiver
        || !self->available()
        || serial == 0
        || confirm > 1
        || kind >= kActions.size()
        || (*output != '\0' && kind != UMBRIEL_SCREENSHOT_MANAGER_V1_KIND_OUTPUT)) {
      umbriel_screenshot_manager_v1_send_failed(resource, serial);
      return;
    }
    Keybind bind;
    bind.action = kActions[kind];
    bind.payload = ScreenshotArg{.output = output, .pipe = {}};
    std::string error;
    if (!self->m_owner->capture(*self->m_server, bind, &error, serial, confirm != 0, freeze)) {
      umbriel_screenshot_manager_v1_send_failed(resource, serial);
    }
  }

  bool ScreenshotProtocol::supportsCursor() const {
    return m_receiver
        && wl_resource_get_version(m_receiver) >= UMBRIEL_SCREENSHOT_MANAGER_V1_IMAGE_WITH_CURSOR_SINCE_VERSION;
  }

  void ScreenshotProtocol::image(
      uint32_t serial, KeybindAction action, int fd, int width, int height, const Pointer& cursor
  ) {
    if (!available()) {
      failed(serial);
      return;
    }
    const auto kind = std::ranges::find(kActions, action) - kActions.begin();
    m_outstanding = true;
    if (cursor.fd >= 0) {
      umbriel_screenshot_manager_v1_send_image_with_cursor(
          m_receiver, serial, static_cast<uint32_t>(kind), fd, width, height, cursor.fd, cursor.x, cursor.y,
          cursor.width, cursor.height
      );
    } else {
      umbriel_screenshot_manager_v1_send_image(m_receiver, serial, static_cast<uint32_t>(kind), fd, width, height);
    }
  }

  void ScreenshotProtocol::cancelled(uint32_t serial) {
    if (m_receiver) {
      umbriel_screenshot_manager_v1_send_cancelled(m_receiver, serial);
    }
  }
  void ScreenshotProtocol::failed(uint32_t serial) {
    if (m_receiver) {
      umbriel_screenshot_manager_v1_send_failed(m_receiver, serial);
    }
  }
} // namespace umbriel
