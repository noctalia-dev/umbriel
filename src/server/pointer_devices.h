#pragma once

#include <memory>
#include <vector>
#include <wayland-server-core.h>

struct wlr_input_device;

namespace umbriel {
  class Server;

  // Owns pointer devices (mice, touchpads, trackpoints, and emulated pointers) and their libinput settings.
  class PointerDevices {
  public:
    explicit PointerDevices(Server& server) : m_server(server) {}
    ~PointerDevices();

    PointerDevices(const PointerDevices&) = delete;
    PointerDevices& operator=(const PointerDevices&) = delete;

    void add(wlr_input_device* device);
    void applyConfig();

  private:
    struct Device {
      PointerDevices* owner = nullptr;
      wlr_input_device* device = nullptr;
      wl_listener destroy{};
    };

    static void onDestroy(wl_listener* listener, void* data);
    static void applyConfig(wlr_input_device* device);

    Server& m_server;
    std::vector<std::unique_ptr<Device>> m_devices;
  };

} // namespace umbriel
