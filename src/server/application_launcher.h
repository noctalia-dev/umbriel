#pragma once

#include "core/application_scope.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace umbriel {
  class Activation;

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

    // `x11Display` names the X display applications can connect to, or is null without one.
    ApplicationLauncher(Activation& activation, std::function<const char*()> x11Display)
        : m_activation(activation), m_x11Display(std::move(x11Display)) {}

    ApplicationLauncher(const ApplicationLauncher&) = delete;
    ApplicationLauncher& operator=(const ApplicationLauncher&) = delete;

    // The Wayland display applications connect to. Nothing can be launched before it exists.
    void setWaylandDisplay(std::string name) { m_waylandDisplay = std::move(name); }
    // From now on, run every application in a transient systemd scope tied to `ownerUnit`. When that is impossible,
    // launches fail instead of leaving applications in the compositor's own unit.
    void requireScopes(const std::string& ownerUnit, const SystemdControlEnvironment& controlEnvironment);
    void spawn(const Launch& launch);

  private:
    Activation& m_activation;
    std::function<const char*()> m_x11Display;
    std::string m_waylandDisplay;
    bool m_scopeRequired = false;
    std::optional<ApplicationScope> m_scope;
    SystemdControlEnvironment m_controlEnvironment;
    uint64_t m_nextScopeId = 1;
  };

} // namespace umbriel
