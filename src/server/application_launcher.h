#pragma once

#include "core/application_scope.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace umbriel {
  class Server;

  // Starts applications as children of the session.
  class ApplicationLauncher {
  public:
    struct Launch {
      const char* command = "";
      // What to call it in the log; the command itself when null.
      const char* description = nullptr;
      // Lets the application's first window take focus and land where it was launched.
      bool activationToken = false;
      bool floating = false;
      std::string_view scratchpad{}; // NOLINT(readability-redundant-member-init): lets callers omit it
      int stdinFd = -1;
    };

    explicit ApplicationLauncher(Server& server) : m_server(server) {}

    ApplicationLauncher(const ApplicationLauncher&) = delete;
    ApplicationLauncher& operator=(const ApplicationLauncher&) = delete;

    // From now on, run every application in a transient systemd scope tied to `ownerUnit`. When that is impossible,
    // launches fail instead of leaving applications in the compositor's own unit.
    void requireScopes(const std::string& ownerUnit, const SystemdControlEnvironment& controlEnvironment);
    void spawn(const Launch& launch);

  private:
    Server& m_server;
    bool m_scopeRequired = false;
    std::optional<ApplicationScope> m_scope;
    SystemdControlEnvironment m_controlEnvironment;
    uint64_t m_nextScopeId = 1;
  };

} // namespace umbriel
