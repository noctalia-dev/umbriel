#pragma once

#include <memory>
#include <vector>
#include <wayland-server-core.h>

struct wlr_input_device;

namespace umbriel {
  class Server;

  // Owns touchscreen devices: their libinput settings and which output each one maps to.
  class TouchDevices {
  public:
    explicit TouchDevices(Server& server) : m_server(server) {}
    ~TouchDevices();

    TouchDevices(const TouchDevices&) = delete;
    TouchDevices& operator=(const TouchDevices&) = delete;

    void add(wlr_input_device* device);
    bool empty() const { return m_devices.empty(); }
    void applyConfig();
    // Recompute the mapping for every touch device. Called on every touch down so a hotplugged or reconfigured target
    // output applies to the next touch sequence without signal hooks.
    void remap();

  private:
    struct Device {
      TouchDevices* owner = nullptr;
      wlr_input_device* device = nullptr;
      wl_listener destroy{};
    };

    static void onDestroy(wl_listener* listener, void* data);
    static void applyConfig(wlr_input_device* device);

    Server& m_server;
    std::vector<std::unique_ptr<Device>> m_devices;
  };

} // namespace umbriel
