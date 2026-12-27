#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace umbriel {

  inline constexpr std::string_view kLaunchTokenEnvironment = "UMBRIEL_LAUNCH_TOKEN";

  // Undo everything the compositor did to the process that a child must not inherit. `wl_event_loop_add_signal` blocks
  // SIGINT/SIGTERM process-wide via sigprocmask, and a blocked mask survives fork and exec. Restore the child defaults
  // before exec, alongside `restoreFileDescriptorLimit`. SIGINT and SIGQUIT also return to their defaults: a launcher
  // that runs the compositor as a background job of a shell without job control, as `start-umbriel` does on dinit,
  // leaves both ignored, and an ignored disposition survives exec too.
  void resetChildSignalState();

  // Reap exited children from a SIGCHLD handler. Unlike SIG_IGN, a handler is not inherited across exec, so programs
  // the compositor's libraries launch start with the default disposition: Xwayland waits for its own xkbcomp child and
  // cannot start when SIGCHLD is ignored. wlroots tolerates its Xwayland launcher being reaped here.
  void installChildReaper();

  using EnvironmentEntry = std::pair<std::string, std::optional<std::string>>;

  // Run a shell command to completion without racing the global child reaper.
  // The command's output goes to stderr; false means it did not complete successfully.
  [[nodiscard]] bool runShellCommand(const std::string& command, std::span<const EnvironmentEntry> environment = {});

  // Send READY=1 from the compositor process. An empty socket path is a no-op.
  [[nodiscard]] bool notifyServiceReady(std::string_view socketPath);

  // Own an inherited readiness pipe and remove its environment variable before
  // any child is launched. The descriptor is closed on exec and after reporting.
  class ServiceReadyPipe {
  public:
    explicit ServiceReadyPipe(const char* environmentVariable);
    ~ServiceReadyPipe();
    ServiceReadyPipe(const ServiceReadyPipe&) = delete;
    ServiceReadyPipe& operator=(const ServiceReadyPipe&) = delete;

    bool present() const { return m_present; }
    bool valid() const { return !m_present || m_fd >= 0; }
    [[nodiscard]] bool notify();

  private:
    bool m_present = false;
    int m_fd = -1;
  };

  // Close every non-standard descriptor before a managed application child
  // hands control to systemd-run. Returns false when a complete close cannot
  // be guaranteed.
  [[nodiscard]] bool closeChildFileDescriptors();

  // Resolve a bare executable against PATH, or validate an explicit path. An
  // empty result means no executable was found.
  std::string resolveExecutable(const char* name);

} // namespace umbriel
