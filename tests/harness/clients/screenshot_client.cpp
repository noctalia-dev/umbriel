#include "umbriel-screen-capture-v1-client-protocol.h"

#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <print>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <wayland-client.h>

namespace {
  using Manager = umbriel_screen_capture_manager_v1;
  struct Client {
    Manager* manager = nullptr;
    umbriel_screenshot_handler_v1* handler = nullptr;
    uint32_t handlerVersion = 2;
    bool unavailable = false;
    off_t bytes = 0;
    uint32_t completed = 0;
    bool valid = true;
  };

  constexpr wl_registry_listener kRegistry{
      .global =
          [](void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t) {
            if (std::string_view(interface) == umbriel_screen_capture_manager_v1_interface.name) {
              static_cast<Client*>(data)->manager = static_cast<Manager*>(
                  wl_registry_bind(registry, name, &umbriel_screen_capture_manager_v1_interface, 2)
              );
            } else if (std::string_view(interface) == umbriel_screenshot_handler_v1_interface.name) {
              static_cast<Client*>(data)->handler = static_cast<umbriel_screenshot_handler_v1*>(wl_registry_bind(
                  registry, name, &umbriel_screenshot_handler_v1_interface, static_cast<Client*>(data)->handlerVersion
              ));
            }
          },
      .global_remove = [](void*, wl_registry*, uint32_t) {},
  };

  constexpr umbriel_screen_capture_manager_v1_listener kListener{
      .frame =
          [](void* data, Manager*, uint32_t serial, const char* output, uint32_t width, uint32_t height) {
            static_cast<Client*>(data)->bytes += static_cast<off_t>(width) * height * 4;
            std::println("frame {} {} {}x{}", serial, output, width, height);
          },
      .cursor = [](void*, Manager*, uint32_t, int fd, int32_t, int32_t, uint32_t, uint32_t) { close(fd); },
      .ready =
          [](void* data, Manager*, uint32_t serial, int fd, uint32_t action) {
            auto& client = *static_cast<Client*>(data);
            struct stat st{};
            const int seals = fcntl(fd, F_GET_SEALS);
            constexpr int required = F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_WRITE;
            client.valid = client.valid
                && seals >= 0
                && (seals & required) == required
                && client.bytes > 0
                && fstat(fd, &st) == 0
                && st.st_size == client.bytes;
            close(fd);
            client.bytes = 0;
            client.completed = serial;
            std::println("ready {} {}", serial, action);
          },
      .color =
          [](void* data, Manager*, uint32_t serial, uint32_t rgb) {
            static_cast<Client*>(data)->completed = serial;
            std::println("color {} {:06x}", serial, rgb);
          },
      .cancelled =
          [](void* data, Manager*, uint32_t serial) {
            static_cast<Client*>(data)->completed = serial;
            std::println("cancelled {}", serial);
          },
      .failed =
          [](void* data, Manager*, uint32_t serial) {
            static_cast<Client*>(data)->completed = serial;
            std::println("failed {}", serial);
          },
      .region = [](void*, Manager*, uint32_t serial, int32_t x, int32_t y, int32_t w,
                   int32_t h) { std::println("region {} {} {} {}x{}", serial, x, y, w, h); },
  };

  constexpr umbriel_screenshot_handler_v1_listener kHandlerListener{
      .unavailable = [](void* data, umbriel_screenshot_handler_v1*) { static_cast<Client*>(data)->unavailable = true; },
      .started = [](void*, umbriel_screenshot_handler_v1*, uint32_t serial, uint32_t kind,
                    uint32_t locked) { std::println("started {} {} {}", serial - 0x80000000U, kind, locked); },
      .option = [](void*, umbriel_screenshot_handler_v1*, const char* name,
                   const char* value) { std::println("option {} {}", name, value); },
  };

  // Receives the compositor's own screenshot actions until it is killed. An idle handler gives up its manager.
  int handleActions(wl_display* display, Client& client, bool idle) {
    umbriel_screenshot_handler_v1_add_listener(client.handler, &kHandlerListener, &client);
    const auto setOptions = [&](uint32_t confirm, double border) {
      umbriel_screenshot_handler_v1_set_options(
          client.handler, client.manager, confirm, 1, 400, 300, 60, 40, 0, wl_fixed_from_double(border),
          wl_fixed_from_double(0.5), 1, 1
      );
    };
    setOptions(0, 2);
    if (client.handlerVersion >= UMBRIEL_SCREENSHOT_HANDLER_V1_SET_REMEMBER_REGION_SINCE_VERSION) {
      umbriel_screenshot_handler_v1_set_remember_region(client.handler, 0);
    }
    // Invalid options must not replace the valid ones.
    setOptions(1, 21);
    if (idle) {
      umbriel_screen_capture_manager_v1_destroy(client.manager);
    }
    if (wl_display_roundtrip(display) < 0) {
      return 1;
    }
    std::println("{}", client.unavailable ? "unavailable" : "handling");
    std::fflush(stdout);
    while (!client.unavailable && wl_display_dispatch(display) >= 0) {
      if (client.completed != 0) {
        umbriel_screen_capture_manager_v1_release(client.manager);
        client.completed = 0;
      }
      std::fflush(stdout);
    }
    return client.unavailable ? 0 : 1;
  }
} // namespace

int main(int argc, char** argv) {
  Client client;
  if (argc > 2 && std::string_view(argv[2]) == "v1") {
    client.handlerVersion = 1;
  }
  auto* display = wl_display_connect(nullptr);
  if (!display) {
    return 1;
  }
  auto* registry = wl_display_get_registry(display);
  wl_registry_add_listener(registry, &kRegistry, &client);
  if (wl_display_roundtrip(display) < 0 || !client.manager) {
    return 1;
  }
  umbriel_screen_capture_manager_v1_add_listener(client.manager, &kListener, &client);
  if (argc > 1 && std::string_view(argv[1]) == "handler") {
    return handleActions(display, client, argc > 2 && std::string_view(argv[2]) == "idle");
  }
  auto await = [&](uint32_t serial) {
    if (wl_display_roundtrip(display) < 0) {
      return false;
    }
    std::println("request {}", serial);
    std::fflush(stdout);
    while (client.completed != serial) {
      if (wl_display_dispatch(display) < 0) {
        return false;
      }
    }
    return client.valid;
  };

  auto capture = [&](uint32_t serial, uint32_t kind, const char* output = "") {
    umbriel_screen_capture_manager_v1_capture(
        client.manager, serial, kind, output, nullptr, serial == 11 || serial == 12, 1, 0, 0, 0, 0
    );
    return await(serial);
  };

  // A second capture must fail until the first batch is released.
  if (!capture(1, UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_OUTPUTS)
      || !capture(2, UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_OUTPUT)) {
    return 1;
  }
  umbriel_screen_capture_manager_v1_release(client.manager);
  if (!capture(3, UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_PICK_OUTPUT)) {
    return 1;
  }
  umbriel_screen_capture_manager_v1_release(client.manager);
  if (!capture(4, UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_PICK_COLOR)
      || !capture(5, UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_PICK_OUTPUT)
      || !capture(6, UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_REGION)) {
    return 1;
  }
  umbriel_screen_capture_manager_v1_release(client.manager);
  // Neither an unknown connector nor a missing focused window may fall back to a desktop capture.
  if (!capture(7, UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_OUTPUT, "missing")
      || !capture(8, UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_WINDOW)
      || !capture(9, UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_OUTPUT, "HEADLESS-1")) {
    return 1;
  }
  umbriel_screen_capture_manager_v1_release(client.manager);
  if (!capture(10, UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_DESKTOP)) {
    return 1;
  }
  umbriel_screen_capture_manager_v1_release(client.manager);
  for (uint32_t serial : {11U, 12U}) {
    if (!capture(serial, UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_REGION)) {
      return 1;
    }
    umbriel_screen_capture_manager_v1_release(client.manager);
  }
  // Invalid requests must leave the manager ready for a valid selection.
  auto region = [&](uint32_t serial, uint32_t modifier, double border, double opacity, uint32_t hints) {
    umbriel_screen_capture_manager_v1_capture_region(
        client.manager, serial, 1, 1, 100, 100, 300, 240, modifier, wl_fixed_from_double(border),
        wl_fixed_from_double(opacity), hints, 1
    );
    return await(serial);
  };
  if (!region(13, 99, 2, 0.5, 1)
      || !region(14, 0, 21, 0.5, 1)
      || !region(15, 0, 2, -0.5, 1)
      || !region(16, 0, 2, 0.5, 2)
      || !region(17, UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_REGION_MODIFIER_SPACE, 2.5, 0.25, 0)) {
    return 1;
  }
  umbriel_screen_capture_manager_v1_release(client.manager);
  // Destroying a picker in progress must give the seat back and leave standalone captures usable.
  umbriel_screen_capture_manager_v1_capture(
      client.manager, 18, UMBRIEL_SCREEN_CAPTURE_MANAGER_V1_KIND_PICK_COLOR, "", nullptr, 0, 1, 0, 0, 0, 0
  );
  umbriel_screen_capture_manager_v1_destroy(client.manager);
  if (wl_display_roundtrip(display) < 0) {
    return 1;
  }
  wl_registry_destroy(registry);
  wl_display_disconnect(display);
}
