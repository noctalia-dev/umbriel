#pragma once

#include "input/lid_state.h"

#include <memory>
#include <optional>
#include <vector>
#include <wayland-server-core.h>

struct wlr_input_device;

namespace umbriel {
  class Server;

  // Owns switch input devices and what the lid switch means: the lid open and close commands.
  class Switches {
  public:
    explicit Switches(Server& server) : m_server(server) {}
    ~Switches();

    Switches(const Switches&) = delete;
    Switches& operator=(const Switches&) = delete;

    void add(wlr_input_device* device);
    // Initial switch events arrive inside backend start; publish their settled state once the session can run
    // commands.
    void start();

  private:
    struct Device {
      Switches* owner = nullptr;
      wlr_input_device* device = nullptr;
      std::optional<LidStateCoordinator::SourceId> lidSource;
      wl_listener destroy{};
      wl_listener toggle{};
    };

    static void onDestroy(wl_listener* listener, void* data);
    static void onToggle(wl_listener* listener, void* data);
    static void onReconcileIdle(void* data);
    void scheduleReconcile();
    void reconcile();

    Server& m_server;
    LidStateCoordinator m_lidState;
    std::vector<std::unique_ptr<Device>> m_devices;
    wl_event_source* m_reconcileIdle = nullptr;
  };

} // namespace umbriel
