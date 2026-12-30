#pragma once

#include "core/application_scope.h"
#include "core/process.h"

#include <functional>
#include <optional>
#include <string>

struct wl_event_source;

namespace umbriel {
  class ApplicationLauncher;
  class Server;

  // The compositor's side of the service manager that started it (systemd or dinit): what the session environment
  // publishes, when it is ready, and how it shuts down. Unused in a nested session.
  class SessionRuntime {
  public:
    explicit SessionRuntime(Server& server) : m_server(server) {}

    SessionRuntime(const SessionRuntime&) = delete;
    SessionRuntime& operator=(const SessionRuntime&) = delete;

    // Reads what the manager handed over, before startup replaces those variables. False when it is unusable.
    [[nodiscard]] bool prepare(const std::string& desktopId);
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

  private:
    Server& m_server;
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
