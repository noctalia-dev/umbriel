#include "server/application_launcher.h"

#include "config/store.h"
#include "core/fdlimit.h"
#include "core/log.h"
#include "core/process.h"
#include "server/activation.h"
#include "server/server.h"
#include "wlr.h"
#include "xwayland/xwayland.h"

#include <cstdlib>
#include <format>
#include <unistd.h>

namespace umbriel {

  namespace {
    constexpr Logger kLog("server");
  }

  void ApplicationLauncher::requireScopes(
      const std::string& ownerUnit, const SystemdControlEnvironment& controlEnvironment
  ) {
    m_scopeRequired = true;
    m_controlEnvironment = controlEnvironment;
    std::string executable = resolveExecutable("systemd-run");
    if (executable.empty()) {
      kLog.warn("application scope isolation unavailable: systemd-run was not found on PATH");
      return;
    }
    if (ownerUnit.empty()) {
      kLog.warn("application scope isolation unavailable: cannot identify the compositor unit");
      return;
    }
    m_scope = ApplicationScope{
        .systemdRun = std::move(executable),
        .partOf = "--property=PartOf=umbriel-session.target",
        .bindsTo = "--property=BindsTo=" + ownerUnit,
        .after = "--property=After=" + ownerUnit,
        .environment = applicationScopeEnvironmentArguments(config().environment.variables),
    };
    kLog.info("application processes will use transient scopes under app.slice");
  }

  void ApplicationLauncher::spawn(const Launch& launch) {
    const auto& [command, description, activationToken, floating, scratchpad, stdinFd] = launch;
    if (m_server.socketName().empty()) {
      kLog.error("cannot spawn before the Wayland socket exists");
      return;
    }

    if (m_scopeRequired && !m_scope) {
      kLog.error("cannot launch application because systemd scope isolation is unavailable");
      return;
    }
    const std::string scopeUnitName = m_scopeRequired
        ? "app-umbriel-" + std::to_string(getpid()) + "-" + std::to_string(m_nextScopeId++) + ".scope"
        : "";
    const std::string scopeUnitArgument = m_scopeRequired ? "--unit=" + scopeUnitName : "";

    wlr_xdg_activation_token_v1* launchToken = nullptr;
    std::string launchTokenName;
    if (activationToken) {
      launchToken = m_server.activation().createLaunchToken();
      if (launchToken != nullptr) {
        const char* name = wlr_xdg_activation_token_v1_get_name(launchToken);
        if (name != nullptr) {
          launchTokenName = name;
        }
      }
    }

    pid_t pid = fork();
    if (pid < 0) {
      if (launchToken != nullptr) {
        wlr_xdg_activation_token_v1_destroy(launchToken);
      }
      kLog.error("cannot launch application: fork failed");
      return;
    }
    if (pid == 0) {
      resetChildSignalState();
      restoreFileDescriptorLimit();
      if (stdinFd >= 0 && dup2(stdinFd, STDIN_FILENO) < 0) {
        _exit(1);
      }
      if (m_scopeRequired
          && (!closeChildFileDescriptors() || !restoreSystemdControlEnvironment(m_controlEnvironment))) {
        _exit(1);
      }
      setenv("WAYLAND_DISPLAY", m_server.socketName().c_str(), 1);
      unsetenv("WAYLAND_SOCKET");
      // The input emulation endpoint is for Xwayland only.
      unsetenv("LIBEI_SOCKET");
      if (m_server.xwayland() != nullptr) {
        setenv("DISPLAY", m_server.xwayland()->displayName(), 1);
      } else {
        // Avoid X11/XWayland fallback into the parent session.
        unsetenv("DISPLAY");
      }
      if (!launchTokenName.empty()) {
        setenv("XDG_ACTIVATION_TOKEN", launchTokenName.c_str(), 1);
        setenv("DESKTOP_STARTUP_ID", launchTokenName.c_str(), 1);
        setenv(kLaunchTokenEnvironment.data(), launchTokenName.c_str(), 1);
      } else {
        unsetenv("XDG_ACTIVATION_TOKEN");
        unsetenv("DESKTOP_STARTUP_ID");
        unsetenv(kLaunchTokenEnvironment.data());
      }
      if (m_scopeRequired) {
        execApplicationInScope(*m_scope, scopeUnitArgument.c_str(), command);
      }
      execl("/bin/sh", "/bin/sh", "-c", command, nullptr);
      _exit(1);
    }

    if (launchToken != nullptr) {
      m_server.activation().track(launchToken, true, pid, floating, scratchpad);
    }
    // Bound the label and the command so a long one cannot push the pid and unit past the log line cap; those two
    // are the only trace a program that starts nothing leaves. Bytes, not display width: a run of zero-width
    // characters has no width to count but still fills the line.
    constexpr std::size_t kMaxLabelBytes = 1024;
    const auto bounded = [](const char* text) {
      std::string_view view = text;
      if (view.size() <= kMaxLabelBytes) {
        return std::string(view);
      }
      std::size_t end = kMaxLabelBytes;
      while (end > 0 && (static_cast<unsigned char>(view[end]) & 0xC0U) == 0x80U) {
        --end;
      }
      return std::string(view.substr(0, end)) + "…";
    };
    const char* label = description == nullptr ? command : description;
    const std::string boundedLabel = bounded(label);
    const std::string commandField =
        description == nullptr ? std::string() : std::format(", command '{}'", bounded(command));
    const std::string ownerUnit = m_scopeRequired ? std::format(", unit {}", scopeUnitName) : std::string();
    kLog.info(
        "launch requested for '{}' (pid {}{}{}) on WAYLAND_DISPLAY={}", boundedLabel, pid, ownerUnit, commandField,
        m_server.socketName()
    );
  }

} // namespace umbriel
