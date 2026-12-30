#pragma once

#include "input/lid_state.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <wayland-server-core.h>

struct wlr_input_device;

namespace umbriel {
  class SessionState;

  // Owns switch input devices and what the lid switch means: the lid open and close commands.
  class Switches {
  public:
    // Starts a configured command, called `setting` in the log.
    using RunCommand = std::function<void(const std::string& command, const char* setting)>;

    Switches(wl_event_loop* loop, const SessionState& session, RunCommand run)
        : m_loop(loop), m_session(session), m_run(std::move(run)) {}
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

    wl_event_loop* m_loop;
    const SessionState& m_session;
    RunCommand m_run;
    LidStateCoordinator m_lidState;
    std::vector<std::unique_ptr<Device>> m_devices;
    wl_event_source* m_reconcileIdle = nullptr;
  };

} // namespace umbriel
