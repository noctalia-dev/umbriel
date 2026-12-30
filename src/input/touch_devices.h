#pragma once

#include <functional>
#include <memory>
#include <utility>
#include <vector>
#include <wayland-server-core.h>

struct wlr_cursor;
struct wlr_input_device;

namespace umbriel {
  // Owns touchscreen devices and their libinput settings.
  class TouchDevices {
  public:
    // `changed` runs after a touchscreen was unplugged.
    TouchDevices(wlr_cursor* cursor, std::function<void()> changed) : m_cursor(cursor), m_changed(std::move(changed)) {}
    ~TouchDevices();

    TouchDevices(const TouchDevices&) = delete;
    TouchDevices& operator=(const TouchDevices&) = delete;

    void add(wlr_input_device* device);
    bool empty() const { return m_devices.empty(); }
    void applyConfig();

  private:
    struct Device {
      TouchDevices* owner = nullptr;
      wlr_input_device* device = nullptr;
      wl_listener destroy{};
    };

    static void onDestroy(wl_listener* listener, void* data);
    static void applyConfig(wlr_input_device* device);

    wlr_cursor* m_cursor;
    std::function<void()> m_changed;
    std::vector<std::unique_ptr<Device>> m_devices;
  };

} // namespace umbriel
