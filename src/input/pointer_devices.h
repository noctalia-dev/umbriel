#pragma once

#include <memory>
#include <vector>
#include <wayland-server-core.h>

struct wlr_input_device;
struct wlr_virtual_pointer_v1;
struct wlr_virtual_pointer_v1_new_pointer_event;

namespace umbriel {
  class Bindings;
  class Cursor;
  class InputCapture;

  // Owns pointer devices (mice, touchpads, trackpoints, and emulated pointers) and their libinput settings.
  class PointerDevices {
  public:
    // Announces wlr-virtual-pointer on `display`.
    PointerDevices(wl_display* display, Cursor& cursor, Bindings& bindings, InputCapture& capture);
    ~PointerDevices();

    PointerDevices(const PointerDevices&) = delete;
    PointerDevices& operator=(const PointerDevices&) = delete;

    void add(wlr_input_device* device);
    void applyConfig();
    // A pointer that an authorized client emulates. An input capture ignores its motion.
    void addEmulated(wlr_input_device* device);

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

    static void onNewVirtual(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);
    static void onVirtualDestroy(wl_listener* listener, void* data);
    // A virtual-pointer client's device runs the same cursor pipeline as a physical pointer.
    void addVirtual(const wlr_virtual_pointer_v1_new_pointer_event& event);
    void attach(wlr_input_device* device);
    static void applyConfig(wlr_input_device* device);

    Cursor& m_cursor;
    Bindings& m_bindings;
    InputCapture& m_capture;
    std::vector<std::unique_ptr<Device>> m_devices;
    std::vector<std::unique_ptr<Virtual>> m_virtual;
    wl_listener m_newVirtual{};
  };

} // namespace umbriel
