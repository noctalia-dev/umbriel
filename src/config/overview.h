#pragma once

#include <cstdint>
#include <string>

namespace umbriel {

  enum class SwitcherStyle : uint8_t { Carousel, Grid, Compact, Icons };

  struct OverviewConfig {
    // Workspace scale when fully zoomed out.
    double zoom = 0.5;
    // Touchpad travel and wheel accumulation in the overview, by the physical direction of the movement rather
    // than the output's workspace axis. Independent of an input device's own scroll_factor.
    double scrollFactorHorizontal = 1.0;
    double scrollFactorVertical = 1.0;
    // Blur the wallpaper behind the filmstrip while the overview is visible. Uses [appearance.blur] parameters;
    // inert when appearance blur is disabled.
    bool backgroundBlur = true;
    // Mirror the output's background- and bottom-layer surfaces inside every workspace preview instead of the flat
    // colors.overview.workspace_background fill. The real bottom layer is hidden while the overview is open, so a
    // surface there appears once per workspace rather than twice at two scales.
    bool workspaceWallpaper = true;
    // Keyboard shortcut badges on overview cards. Pressing a badge key focuses
    // that window and closes the overview.
    bool shortcuts = true;
    // Window title on every overview card.
    bool titles = true;
    // Close button on every overview card.
    bool closeButtons = true;
    // Favorite badge keys in preference order, one ASCII character each.
    std::string shortcutKeys = "1234567890";
    // Enable right-button drag navigation in the overview.
    bool rightButtonPan = false;
    struct Spread {
      bool allWorkspaces = true;
      bool allOutputs = true;
      // Live miniatures of the output's workspaces along its workspace-axis edge: click to switch, drop a card to
      // move its window.
      bool workspaceStrip = true;
      // Scale on the built-in miniature size.
      double stripSize = 1.0;
      bool showAppIcon = false;
      bool operator==(const Spread&) const = default;
    } spread;
    struct Switcher {
      SwitcherStyle style = SwitcherStyle::Carousel;
      bool mru = false;
      bool showCaption = true;
      bool showCount = true;
      bool showAppIcon = true;
      bool colorizeIcons = false;
      bool showAllOutputs = true;
      bool currentWorkspaceOnly = false;
      bool operator==(const Switcher&) const = default;
    } switcher;
    bool operator==(const OverviewConfig&) const = default;
  };

} // namespace umbriel
