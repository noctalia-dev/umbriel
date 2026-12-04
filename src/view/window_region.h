#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

extern "C" {
#include <wlr/util/box.h>
}

namespace umbriel {
  enum class WindowRegion : uint8_t { Left, Right, Top, Bottom, TopLeft, TopRight, BottomLeft, BottomRight };
  constexpr int kDropZoneEdge = 16;
  constexpr int kDropZoneCornerSpan = 100;
  constexpr int kDropZoneDwellMs = 150;
  // The number of regions, and the index of each one in a region mask.
  inline constexpr size_t kWindowRegionCount = 8;

  // A set of regions, one bit each.
  using WindowRegionMask = uint32_t;
  constexpr WindowRegionMask windowRegionBit(WindowRegion region) { return 1U << static_cast<uint32_t>(region); }

  // The one spelling of each region, indexed by `WindowRegion`; `window-set-region` and shell completion both read it.
  std::span<const std::string_view> windowRegionNames();
  std::string_view windowRegionName(WindowRegion region);
  std::optional<WindowRegion> windowRegionNamed(std::string_view name);
  wlr_box windowRegionBox(const wlr_box& area, WindowRegion region, int spacing);
  // Output coordinates and thresholds are logical. `closed` holds the regions the pointer cannot land in: a zone the
  // policy turned off, or an edge shared with another output until the drag dwell expires.
  std::optional<WindowRegion> dropZoneAt(const wlr_box& output, double x, double y, WindowRegionMask closed);
} // namespace umbriel
