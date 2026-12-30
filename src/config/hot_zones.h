#pragma once

#include "config/keybind.h"

#include <array>
#include <optional>

namespace umbriel {

  struct HotCornerConfig {
    bool enabled = false;
    int delayMs = 500;
    std::optional<Keybind> action;
    bool operator==(const HotCornerConfig&) const = default;
  };

  struct HotCornersConfig {
    // Corners are ordered top-left, top-right, bottom-left, bottom-right.
    std::array<HotCornerConfig, 4> corners;
    bool operator==(const HotCornersConfig&) const = default;
  };

  struct HotEdgeConfig {
    bool enabled = false;
    int resistancePx = 300;
    std::optional<Keybind> action;
    bool overview = false;
    bool operator==(const HotEdgeConfig&) const = default;
  };

  struct HotEdgesConfig {
    // Edges are ordered left, right, top, bottom, matching OutputDirection.
    std::array<HotEdgeConfig, 4> edges;
    bool operator==(const HotEdgesConfig&) const = default;
  };

} // namespace umbriel
