#pragma once

#include "config/layout.h"
#include "config/value_parse.h"
#include "config/workspaces.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace umbriel {

  enum class VrrMode {
    Disabled,
    Always,
    Fullscreen,
    // Like Fullscreen, but counts fullscreen windows on every workspace of the output, not only the active one.
    FullscreenAny,
  };

  enum class HdrMode {
    Off,
    On,
    Auto,
    Fullscreen,
  };

  enum class SdrTransfer {
    Gamma22,
    Srgb,
  };

  // SDR content policy for a characterized panel. `Native` stages no SDR
  // output transform at all (pixels stay as they are without a profile);
  // `Srgb` maps untagged SDR from sRGB into the panel's colorimetry.
  enum class SdrGamut {
    Srgb,
    Native,
  };

  constexpr std::string_view hdrModeName(HdrMode mode) {
    switch (mode) {
    case HdrMode::Off:
      return "off";
    case HdrMode::On:
      return "on";
    case HdrMode::Auto:
      return "auto";
    case HdrMode::Fullscreen:
      return "fullscreen";
    }
    return "off";
  }

  constexpr bool vrrEnabled(VrrMode mode, bool fullscreen) {
    return mode == VrrMode::Always || ((mode == VrrMode::Fullscreen || mode == VrrMode::FullscreenAny) && fullscreen);
  }

  constexpr bool hdrEnabled(HdrMode mode, bool fullscreen, bool autoEligible) {
    return mode == HdrMode::On
        || (mode == HdrMode::Auto && autoEligible)
        || (mode == HdrMode::Fullscreen && fullscreen);
  }

  constexpr bool effectiveVrrEnabled(
      VrrMode outputMode, bool outputFullscreen, std::optional<VrrMode> windowMode, bool windowFullscreen
  ) {
    return windowMode ? vrrEnabled(*windowMode, windowFullscreen) : vrrEnabled(outputMode, outputFullscreen);
  }

  constexpr bool tearingEnabled(bool outputAllowed, std::optional<bool> windowOverride, bool clientHintAsync) {
    return outputAllowed && windowOverride.value_or(clientHintAsync);
  }

  struct OutputRule {
    std::string name;
    // False powers the monitor off, removes it from the layout, and hides its
    // workspaces from the desktop. Content is preserved while disabled.
    bool enabled = true;
    std::optional<OutputMode> mode;
    std::optional<std::array<int, 2>> position;
    std::optional<double> scale;
    std::optional<int> transform;
    VrrMode vrr = VrrMode::Disabled;
    bool focusAtStartup = false;
    // Global safety gate. Even a client async hint or a window-rule override
    // cannot request tearing unless the owning output enables it.
    bool allowTearing = false;
    // Allow eligible fullscreen buffers to bypass composition on this output.
    bool directScanout = true;
    HdrMode hdr = HdrMode::Off;
    float sdrWhite = 203.0F;
    SdrTransfer sdrTransfer = SdrTransfer::Gamma22;
    // Panel characterization for SDR gamut limiting: "none", "edid", or a path
    // to an ICC matrix-shaper display profile. The bytes are parsed at apply
    // time and an unreadable path falls back to "edid". The mtime stamps the
    // rule so a reload of an edited profile re-reads it (change detection and
    // the characterization cache both key on it).
    std::string colorProfile = "none";
    std::int64_t colorProfileMtime = 0;
    SdrGamut sdrGamut = SdrGamut::Native;
    std::optional<std::string> screenEffect;     // "off" disables the default
    std::optional<std::string> screenCastEffect; // "off" disables effects.screen_cast here
    // Render bit depth for SDR output: 8 (default) or 10 for 10-bit SDR.
    int bitDepth = 8;
    struct GlobalWorkspaces {
      bool operator==(const GlobalWorkspaces&) const = default;
    };
    // Explicit workspace inventory. A count creates anonymous positional
    // members, a string list declares globally unique named workspaces homed on
    // this output (with global mode), and "global" gives every workspace on the
    // output a global name. Omitted is dynamic.
    using WorkspaceInventory = std::variant<size_t, std::vector<std::string>, GlobalWorkspaces>;
    std::optional<WorkspaceInventory> workspaces;
    // Smallest workspace count a dynamic output keeps. Rejected alongside an
    // explicit inventory, which already states an exact count.
    int minWorkspaces = 1;
    // Wrap a workspace step around the ends of the inventory instead of stopping
    // there: workspace-next/previous and the window and column move variants that
    // name a step.
    bool cyclicWorkspaces = false;
    // Direction this output's workspaces are arranged along. Scrolling layouts on
    // it scroll perpendicular to this.
    WorkspaceAxis workspaceAxis = WorkspaceAxis::Vertical;
    struct Layout {
      // Layout mode inherited by workspaces on this output.
      std::optional<LayoutMode> mode;
      struct Scrolling {
        // Initial strip-axis extent inherited by workspaces on this output.
        std::optional<double> defaultExtentFraction;
        std::optional<UnderfullStripAlign> underfullStripAlign;
        bool operator==(const Scrolling&) const = default;
      } scrolling;
      bool operator==(const Layout&) const = default;
    } layout;
    bool operator==(const OutputRule&) const = default;
  };

} // namespace umbriel
