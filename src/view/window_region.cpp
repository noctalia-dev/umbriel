#include "view/window_region.h"

#include <algorithm>
#include <array>
#include <utility>

namespace umbriel {
  namespace {
    constexpr std::array<std::string_view, 8> kWindowRegionNames{"left",        "right",       "top",
                                                                 "bottom",      "top_left",    "top_right",
                                                                 "bottom_left", "bottom_right"};
  }

  std::span<const std::string_view> windowRegionNames() { return kWindowRegionNames; }

  std::string_view windowRegionName(WindowRegion region) { return kWindowRegionNames[static_cast<size_t>(region)]; }

  std::optional<WindowRegion> windowRegionNamed(std::string_view name) {
    for (size_t i = 0; i < kWindowRegionNames.size(); ++i) {
      if (name == kWindowRegionNames[i]) {
        return static_cast<WindowRegion>(i);
      }
    }
    return std::nullopt;
  }

  wlr_box windowRegionBox(const wlr_box& area, WindowRegion region, int spacing) {
    const bool right =
        region == WindowRegion::Right || region == WindowRegion::TopRight || region == WindowRegion::BottomRight;
    const bool splitX = region != WindowRegion::Top && region != WindowRegion::Bottom;
    const bool splitY = region != WindowRegion::Left && region != WindowRegion::Right;
    const bool bottom =
        region == WindowRegion::Bottom || region == WindowRegion::BottomLeft || region == WindowRegion::BottomRight;
    const int gapX = std::clamp(spacing, 0, std::max(0, area.width));
    const int gapY = std::clamp(spacing, 0, std::max(0, area.height));
    const int leftWidth = std::max(0, area.width - gapX) / 2;
    const int topHeight = std::max(0, area.height - gapY) / 2;
    return {
        .x = area.x + (right ? leftWidth + gapX : 0),
        .y = area.y + (bottom ? topHeight + gapY : 0),
        .width = splitX ? (right ? std::max(0, area.width - gapX - leftWidth) : leftWidth) : area.width,
        .height = splitY ? (bottom ? std::max(0, area.height - gapY - topHeight) : topHeight) : area.height,
    };
  }

  std::optional<WindowRegion> dropZoneAt(const wlr_box& output, double x, double y, WindowRegionMask closed) {
    if (output.width <= 0
        || output.height <= 0
        || x < output.x
        || y < output.y
        || x >= output.x + output.width
        || y >= output.y + output.height) {
      return std::nullopt;
    }
    const auto isClosed = [closed](WindowRegion region) { return (closed & windowRegionBit(region)) != 0; };
    const double left = x - output.x;
    const double right = output.x + output.width - x;
    const double top = y - output.y;
    const double bottom = output.y + output.height - y;
    // A closed edge takes its corner strips with it: the corner is reached through the edge it shares.
    const bool onLeft = left < kDropZoneEdge && !isClosed(WindowRegion::Left);
    const bool onRight = right <= kDropZoneEdge && !isClosed(WindowRegion::Right);
    const bool onTop = top < kDropZoneEdge && !isClosed(WindowRegion::Top);
    const bool onBottom = bottom <= kDropZoneEdge && !isClosed(WindowRegion::Bottom);
    // The pointer is in a corner when it is inside the corner's span. A corner that catches nothing takes the pointer
    // with it, rather than handing it to the edge it shares.
    if ((onLeft && top < kDropZoneCornerSpan) || (onTop && left < kDropZoneCornerSpan)) {
      if (isClosed(WindowRegion::TopLeft)) {
        return std::nullopt;
      }
      return WindowRegion::TopLeft;
    }
    if ((onRight && top < kDropZoneCornerSpan) || (onTop && right <= kDropZoneCornerSpan)) {
      if (isClosed(WindowRegion::TopRight)) {
        return std::nullopt;
      }
      return WindowRegion::TopRight;
    }
    if ((onLeft && bottom <= kDropZoneCornerSpan) || (onBottom && left < kDropZoneCornerSpan)) {
      if (isClosed(WindowRegion::BottomLeft)) {
        return std::nullopt;
      }
      return WindowRegion::BottomLeft;
    }
    if ((onRight && bottom <= kDropZoneCornerSpan) || (onBottom && right <= kDropZoneCornerSpan)) {
      if (isClosed(WindowRegion::BottomRight)) {
        return std::nullopt;
      }
      return WindowRegion::BottomRight;
    }
    if (onTop) {
      return WindowRegion::Top;
    }
    if (onBottom) {
      return WindowRegion::Bottom;
    }
    if (onLeft) {
      return WindowRegion::Left;
    }
    if (onRight) {
      return WindowRegion::Right;
    }
    return std::nullopt;
  }
} // namespace umbriel
