#pragma once

#include "core/application_scope.h"
#include "core/process.h"
#include "output/session_handoff.h"

#include <functional>
#include <optional>
#include <string>
#include <utility>

struct wl_event_loop;
struct wl_event_source;

namespace umbriel {
  class ApplicationLauncher;
  class SessionState;

  // The compositor's side of what started it: with the service manager (systemd or dinit), what the session environment
  // publishes, when it is ready, and how it shuts down; with a login manager, the screen passing between the two.
  class SessionRuntime {
  public:
    struct Hooks {
      std::function<void()> stop;
      // Hides the desktop and takes input from every window.
      std::function<void()> hideDesktop;
      // Puts the login manager's image on the outputs.
      std::function<void()> showExitFrame;
    };

    SessionRuntime(const SessionState& state, Hooks hooks) : m_state(state), m_hooks(std::move(hooks)) {}

    SessionRuntime(const SessionRuntime&) = delete;
    SessionRuntime& operator=(const SessionRuntime&) = delete;

    // Reads what the manager handed over, before startup replaces those variables. False when it is unusable.
    [[nodiscard]] bool prepare(wl_event_loop* loop, bool nested, const std::string& desktopId);
    // Runs before NOTIFY_SOCKET is cleared. Under systemd, applications launch in scopes of their own.
    void detectServiceManager(ApplicationLauncher& launcher);
    [[nodiscard]] bool publishEnvironment();
    [[nodiscard]] bool reportReady();
    // Undoes publishEnvironment() for services that outlive the session.
    void clearEnvironment();

    // Ends the session through its manager when it has one, else stops the compositor directly.
    void requestExit();
    bool exitRequested() const { return m_exitRequested; }
    void stopWatchingExit();

    SessionHandoff& handoff() { return m_handoff; }
    // Hides the session and starts handing the display over, when a login manager takes it back.
    void handOver();

  private:
    const SessionState& m_state;
    Hooks m_hooks;
    SessionHandoff m_handoff;
    wl_event_loop* m_loop = nullptr;
    bool m_nested = false;
    std::string m_desktopId;
    std::optional<ServiceReadyPipe> m_dinitReady;
    // The dinitctl invocation for this session, empty outside dinit.
    std::string m_dinitControl;
    std::string m_systemctl;
    std::string m_notifySocket;
    SystemdControlEnvironment m_controlEnvironment;
    std::function<bool()> m_clearEnvironment;
    bool m_environmentPublished = false;
    bool m_shutdownAvailable = false;
    bool m_exitRequested = false;
    int m_exitFd = -1;
    wl_event_source* m_exitSource = nullptr;
  };

} // namespace umbriel
