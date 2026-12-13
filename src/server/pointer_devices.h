#pragma once

#include <memory>
#include <vector>
#include <wayland-server-core.h>

struct wlr_input_device;
struct wlr_virtual_pointer_v1;
struct wlr_virtual_pointer_v1_new_pointer_event;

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
    // A virtual-pointer client's device runs the same cursor pipeline as a physical pointer.
    void addVirtual(const wlr_virtual_pointer_v1_new_pointer_event& event);
    bool isVirtual(const wlr_input_device* device) const;

  private:
    struct Device {
      PointerDevices* owner = nullptr;
      wlr_input_device* device = nullptr;
      wl_listener destroy{};
    };

    struct Virtual {
      PointerDevices* owner = nullptr;
      wlr_virtual_pointer_v1* vpointer = nullptr;
      wl_listener destroy{};
    };

    static void onDestroy(wl_listener* listener, void* data);
    static void onVirtualDestroy(wl_listener* listener, void* data);
    static void applyConfig(wlr_input_device* device);

    Server& m_server;
    std::vector<std::unique_ptr<Device>> m_devices;
    std::vector<std::unique_ptr<Virtual>> m_virtual;
  };

} // namespace umbriel
