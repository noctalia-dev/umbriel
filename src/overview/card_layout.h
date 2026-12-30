#pragma once

#include "overview/preview_metrics.h"

#include <algorithm>
#include <array>

struct wlr_scene_tree;

namespace umbriel {

  class DesktopOutput;
  class OverviewZoom;

  // Where a card sits this frame, and how it draws.
  struct CardPose {
    wlr_box box{};
    double zoom = 1.0;
    float opacity = 1.0F;
    float shadowAlpha = 1.0F;
    // Fractional box the card tree presents `box` at.
    wlr_fbox presented{};
  };

  // Everything one layout of a card follows besides the window it shows.
  struct CardLayout {
    const PreviewMetrics& metrics;
    const OverviewZoom& zoom;
    CardPose pose;
    // The output the card is drawn on, which is not its workspace's when the spread gathers windows.
    const DesktopOutput& output;
    std::array<float, 4> borderColor{};
    bool focused = false;
    // Laid out in the spread's grid rather than in its workspace's preview.
    bool spread = false;
    // The badge and controls show: nothing is dragging the card and the spread has a cell for it.
    bool controls = true;
    bool closeHovered = false;
    bool closePressed = false;
    // Takes the shadows the workspace pools below every tile; null keeps them under the card.
    wlr_scene_tree* shadowPool = nullptr;
  };

  // A laid out card's frame as its badge and controls see it: the content box in layout coordinates, the zoomed title
  // bar above it, and the corner radius of anything drawn unscaled over it.
  struct CardFrame {
    wlr_box box{};
    int titleBarHeight = 0;
    int radius = 0;
  };

  // Inset of a shortcut badge, close button, or title pill from the card edge it hugs.
  inline constexpr int kCardControlMargin = 6;

  // Offset of an item of `itemExtent` along a card edge at `origin` with `extent`: just far enough to clear
  // `clipStart`, the start of the usable area, never past the card's opposite inset, where a card scrolled out of view
  // keeps it.
  inline int cardControlInset(int origin, int extent, int itemExtent, int clipStart) {
    return std::clamp(
        std::max(clipStart, origin) + kCardControlMargin - origin, kCardControlMargin,
        extent - itemExtent - kCardControlMargin
    );
  }

} // namespace umbriel
