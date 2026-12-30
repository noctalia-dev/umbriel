#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace umbriel {

  bool nestedSession();
  void setNestedSession(bool nested);

  enum class ModifierKey {
    Super,
    Alt,
    Control,
    Shift,
  };

  struct GeneralConfig {
    std::vector<std::string> autostart;
    // Symbolic `Mod` in keybinds. Unset preserves the runtime default:
    // Super on DRM, Alt when running nested.
    std::optional<ModifierKey> modKey;
    uint32_t modMask() const;
    // What the user calls that key.
    std::string_view modKeyName() const;
    // Start wlroots' Xwayland server (lazily) for X11 app support. Requires restart.
    bool xwayland = true;
    // Present outputs to X11 clients at their physical resolution, so they render at native size instead of being
    // upscaled on scaled outputs. Requires restart.
    bool xwaylandNativeResolution = false;
    // Run an XSETTINGS manager in Xwayland that announces the X screen scale and cursor theme. Requires restart.
    bool xwaylandXsettings = true;
    // Connector or monitor identity to publish as the X11 primary. Empty leaves RandR unmanaged.
    std::string xwaylandPrimaryOutput;
    // Wait for composed NVIDIA output frames when no explicit synchronization timeline is available.
    bool nvidiaSyncWorkaround = true;
    // Show the keybinds cheatsheet overlay on startup.
    bool showCheatsheet = true;
    // Honor activation requests by focusing and revealing the target window.
    bool focusOnActivate = false;
    // Hang a modal dialog on its parent's frame, so it follows the parent and holds its input.
    bool attachModalDialogs = true;
    // Honor maximized state restored by a client while its window opens.
    bool honorRestoredMaximize = false;
    bool operator==(const GeneralConfig&) const = default;
  };

  struct DrmConfig {
    // Absolute card or render-node paths. Either node excludes the whole GPU.
    std::vector<std::string> ignoredDevices;
    // Canonical PCI domain:bus:slot.function addresses.
    std::vector<std::string> ignoredPciAddresses;

    bool configured() const { return !ignoredDevices.empty() || !ignoredPciAddresses.empty(); }
    bool operator==(const DrmConfig&) const = default;
  };

  struct EnvironmentConfig {
    // Ordered NAME=value pairs exported to the compositor and the native session's systemd user manager.
    std::vector<std::pair<std::string, std::string>> variables;
    bool operator==(const EnvironmentConfig&) const = default;
  };

  struct EventsConfig {
    std::string lidClose;
    std::string lidOpen;
    bool operator==(const EventsConfig&) const = default;
  };

} // namespace umbriel
