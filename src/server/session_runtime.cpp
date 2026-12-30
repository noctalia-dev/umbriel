#include "server/session_runtime.h"

#include "config/store.h"
#include "core/fdlimit.h"
#include "core/log.h"
#include "core/session_state.h"
#include "server/application_launcher.h"
#include "umbriel_session_services.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <format>
#include <ranges>
#include <sstream>
#include <string_view>
#include <unistd.h>
#include <vector>
#include <wayland-server-core.h>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");

    std::string shellQuote(std::string_view value) {
      std::string quoted("'");
      for (const char character : value) {
        if (character == '\'') {
          quoted += "'\\''";
        } else {
          quoted += character;
        }
      }
      quoted += '\'';
      return quoted;
    }

    const std::string kSessionVariables =
        "WAYLAND_DISPLAY DISPLAY XDG_CURRENT_DESKTOP XDG_SESSION_DESKTOP XDG_SESSION_TYPE "
        "XCURSOR_THEME XCURSOR_SIZE UMBRIEL_SOCKET";

    std::string activationCommand(const std::string& arguments) {
      // Autolaunch over X11 would block on Xwayland while the event loop is stopped.
      return "if [ -z \"${DBUS_SESSION_BUS_ADDRESS:-}\" ] && [ -S \"${XDG_RUNTIME_DIR:-}/bus\" ]; then "
             "export DBUS_SESSION_BUS_ADDRESS=\"unix:path=$XDG_RUNTIME_DIR/bus\"; fi; "
             "if [ -n \"${DBUS_SESSION_BUS_ADDRESS:-}\" ] "
             "&& command -v dbus-update-activation-environment >/dev/null 2>&1; then "
             "dbus-update-activation-environment"
          + arguments
          + " || { echo 'umbriel: failed to update the D-Bus activation environment' >&2; exit 1; }; fi; ";
    }

    bool activationSetting(std::string_view name) {
      // The login session owns the bus and service manager connections.
      return !std::ranges::contains(kSystemdControlEnvironmentVariables, name)
          && name != "DBUS_SYSTEM_BUS_ADDRESS"
          && name != "DINIT_SOCKET_PATH";
    }

    std::string graphicalActivationArguments(bool desktop, bool clear) {
      std::string arguments;
      std::istringstream names(kSessionVariables);
      for (std::string name; names >> name;) {
        // Explicit cursor settings take precedence. Send each name only once, including at logout.
        if (desktop && std::ranges::contains(config().environment.variables | std::views::keys, name)) {
          continue;
        }
        arguments += ' ' + name;
        if (clear) {
          arguments += '=';
        }
      }
      return arguments;
    }

    std::function<bool()> activationCleanup(bool desktop) {
      std::string arguments = graphicalActivationArguments(desktop, true);
      // Keep the original importer environment across configuration reloads. The
      // activation API can only replace values, so clear previously absent ones.
      std::vector<EnvironmentEntry> original;
      for (const auto& [name, value] : config().environment.variables) {
        const char* previous = std::getenv(name.c_str());
        original.emplace_back(name, previous ? std::optional<std::string>(previous) : std::nullopt);
        if (desktop && activationSetting(name)) {
          arguments += " " + name + (previous ? "" : "=");
        }
      }
      return [command = activationCommand(arguments), original = std::move(original)] {
        return runShellCommand(command, original);
      };
    }

    std::string sessionEnvironmentCommand(bool managedReadiness, const std::string& dinitControl, bool desktop) {
      std::string configuredAssignments;
      std::string activation = graphicalActivationArguments(desktop, false);
      for (const auto& [name, value] : config().environment.variables) {
        const auto assignment = ' ' + shellQuote(std::format("{}={}", name, value));
        configuredAssignments += assignment;
        if (desktop && activationSetting(name)) {
          activation += assignment;
        }
      }

      const std::string publishConfigured =
          configuredAssignments.empty() ? "" : " && systemctl --user set-environment" + configuredAssignments;
      // A direct launch cannot start packaged systemd services when they were omitted at build time.
      const bool publishSystemd = UMBRIEL_SYSTEMD_SESSION_SERVICES != 0 || managedReadiness;
      std::string command = "variables='" + kSessionVariables + "'; ";
      if (!dinitControl.empty()) {
        std::string assignments;
        std::istringstream names(kSessionVariables);
        for (std::string name; names >> name;) {
          if (const char* value = std::getenv(name.c_str()); value != nullptr) {
            assignments += ' ' + shellQuote(name + '=' + value);
          }
        }
        command += dinitControl
            + " unsetenv $variables && "
            + dinitControl
            + " setenv"
            + assignments
            + configuredAssignments
            + " || { echo 'umbriel: failed to publish the session environment' >&2; exit 1; }; ";
      } else if (publishSystemd) {
        command += "systemd_ready=false; "
                   "if command -v systemctl >/dev/null 2>&1 && systemctl --user show-environment >/dev/null 2>&1; then "
                   "if systemctl --user import-environment $variables";
        command += publishConfigured;
        command += "; then systemd_ready=true; else "
                   "echo 'umbriel: failed to publish the session environment' >&2; exit 1; fi; fi; ";
      }
      command += activationCommand(activation);
      if (!dinitControl.empty() || !publishSystemd) {
        return command;
      }
      if (managedReadiness) {
        command += "$systemd_ready";
      } else {
        command += "if $systemd_ready; then systemctl --user start --no-block umbriel-session.target; fi";
      }
      return command;
    }
  } // namespace

  bool SessionRuntime::prepare(wl_event_loop* loop, bool nested, const std::string& desktopId) {
    m_loop = loop;
    m_nested = nested;
    m_desktopId = desktopId;
    // Consumes the variable, which must not reach applications started from a nested session either.
    m_dinitReady.emplace("UMBRIEL_DINIT_READY_FD");
    if (m_nested) {
      return true;
    }
    if (m_dinitReady->present()) {
      if (!m_dinitReady->valid()) {
        kLog.error("invalid session readiness pipe: {}", std::strerror(errno));
        return false;
      }
      const std::string executable = resolveExecutable("dinitctl");
      const char* socketPath = std::getenv("DINIT_SOCKET_PATH");
      const char* runtime = std::getenv("XDG_RUNTIME_DIR");
      const char* home = std::getenv("HOME");
      const std::string controlSocket = socketPath != nullptr && socketPath[0] != '\0' ? socketPath
          : runtime != nullptr && runtime[0] != '\0' ? std::string(runtime) + "/dinitctl"
          : home != nullptr                          ? std::string(home) + "/.dinitctl"
                                                     : "";
      if (executable.empty() || controlSocket.empty()) {
        kLog.error("cannot locate the dinit session controller");
        return false;
      }
      m_dinitControl = shellQuote(executable) + " --user --socket-path " + shellQuote(controlSocket);
      m_shutdownAvailable = true;
    }
    // Capture login values before startup replaces the cursor and consumes NOTIFY_SOCKET.
    // Standalone dinit sessions leave the graphical cleanup to the launcher.
    if (m_dinitControl.empty() || !m_desktopId.empty()) {
      m_clearEnvironment = activationCleanup(!m_desktopId.empty());
    }
    return true;
  }

  void SessionRuntime::detectServiceManager(ApplicationLauncher& launcher) {
    if (!m_dinitControl.empty() || !isDirectSystemdService(getpid(), std::getenv("SYSTEMD_EXEC_PID"))) {
      return;
    }
    if (const char* socket = std::getenv("NOTIFY_SOCKET"); socket != nullptr) {
      m_notifySocket = socket;
    }
    m_systemctl = resolveExecutable("systemctl");
    m_controlEnvironment = captureSystemdControlEnvironment();
    const std::string ownerUnit = currentSystemdUnit();
    const std::string expectedUnit = m_desktopId.empty() ? "umbriel.service" : "umbriel@" + m_desktopId + ".service";
    m_shutdownAvailable = ownerUnit == expectedUnit && !m_systemctl.empty();
    launcher.requireScopes(ownerUnit, m_controlEnvironment);
  }

  bool SessionRuntime::publishEnvironment() {
    const std::string command =
        sessionEnvironmentCommand(!m_notifySocket.empty(), m_dinitControl, !m_desktopId.empty());
    if (runShellCommand(command)) {
      m_environmentPublished = true;
      return true;
    }
    kLog.error("session environment synchronization failed: {}", std::strerror(errno));
    return m_notifySocket.empty() && m_dinitControl.empty();
  }

  bool SessionRuntime::reportReady() {
    if (!notifyServiceReady(m_notifySocket) || (!m_nested && !m_dinitReady->notify())) {
      kLog.error("failed to report session readiness: {}", std::strerror(errno));
      return false;
    }
    m_dinitReady.reset();
    return true;
  }

  void SessionRuntime::clearEnvironment() {
    if (m_environmentPublished && m_clearEnvironment && !m_clearEnvironment()) {
      kLog.warn("failed to clear the D-Bus display environment");
    }
  }

  void SessionRuntime::requestExit() {
    if (m_state.stopping() || m_exitRequested) {
      return;
    }
    if (!m_shutdownAvailable) {
      m_hooks.stop();
      return;
    }
    // Managed shutdown can unmap the desktop before the compositor receives SIGTERM.
    if (m_handoff.connected()) {
      handOver();
      m_hooks.showExitFrame();
    }
    m_exitRequested = true;
    int resultPipe[2]{-1, -1};
    if (pipe2(resultPipe, O_CLOEXEC | O_NONBLOCK) != 0) {
      kLog.error("cannot create session shutdown pipe: {}", std::strerror(errno));
      m_hooks.stop();
      return;
    }
    m_exitSource = wl_event_loop_add_fd(
        m_loop, resultPipe[0], WL_EVENT_READABLE,
        [](int fd, uint32_t mask, void* data) {
          auto* self = static_cast<SessionRuntime*>(data);
          char result = 0;
          ssize_t size = 0;
          do {
            size = read(fd, &result, sizeof(result));
          } while (size < 0 && errno == EINTR);
          if (size < 0 && errno == EAGAIN && (mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR)) == 0) {
            return 0;
          }
          wl_event_source_remove(self->m_exitSource);
          self->m_exitSource = nullptr;
          close(fd);
          self->m_exitFd = -1;
          if (size != 1 || result != 'x') {
            kLog.error("session shutdown request failed; stopping the compositor directly");
            self->m_hooks.stop();
          }
          return 0;
        },
        this
    );
    if (m_exitSource == nullptr) {
      close(resultPipe[0]);
      close(resultPipe[1]);
      kLog.error("cannot monitor the session shutdown request");
      m_hooks.stop();
      return;
    }
    m_exitFd = resultPipe[0];
    const std::string command = m_dinitControl.empty()
        ? shellQuote(m_systemctl)
            + " --user start --job-mode=replace-irreversibly --no-block umbriel-shutdown.target 1>&2 && printf x"
        : m_dinitControl + " stop --force --no-wait umbriel 1>&2 && printf x";
    const pid_t pid = fork();
    if (pid == 0) {
      resetChildSignalState();
      restoreFileDescriptorLimit();
      close(resultPipe[0]);
      if (dup2(resultPipe[1], STDOUT_FILENO) < 0
          || fcntl(STDOUT_FILENO, F_SETFD, 0) < 0
          || !closeChildFileDescriptors()
          || (m_dinitControl.empty() && !restoreSystemdControlEnvironment(m_controlEnvironment))) {
        _exit(1);
      }
      execl("/bin/sh", "/bin/sh", "-c", command.c_str(), nullptr);
      _exit(1);
    }
    if (pid < 0) {
      kLog.error("cannot fork the session shutdown request: {}", std::strerror(errno));
      m_hooks.stop();
    }
    close(resultPipe[1]);
  }

  void SessionRuntime::handOver() {
    if (!m_handoff.connected()) {
      return;
    }
    m_hooks.hideDesktop();
    // A requested exit already asked for the image, and asking again drops it.
    if (!m_exitRequested) {
      m_handoff.prepareExit();
    }
  }

  void SessionRuntime::stopWatchingExit() {
    if (m_exitSource != nullptr) {
      wl_event_source_remove(m_exitSource);
      m_exitSource = nullptr;
    }
    if (m_exitFd >= 0) {
      close(m_exitFd);
      m_exitFd = -1;
    }
  }

} // namespace umbriel
