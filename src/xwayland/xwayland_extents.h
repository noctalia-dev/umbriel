#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>

namespace umbriel {

  // Client-side drop-shadow margins advertised via _GTK_FRAME_EXTENTS (CARDINAL[4]: left, right, top, bottom)
  // in X11 pixels.
  struct XwaylandFrameExtents {
    int left = 0;
    int right = 0;
    int top = 0;
    int bottom = 0;

    bool empty() const { return left == 0 && right == 0 && top == 0 && bottom == 0; }
    bool operator==(const XwaylandFrameExtents&) const = default;
  };

  struct XwaylandBox {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    bool operator==(const XwaylandBox&) const = default;
  };

  constexpr XwaylandFrameExtents frameExtentsForSurface(int width, int height, const XwaylandFrameExtents& ext) {
    const int64_t horizontal = int64_t{ext.left} + ext.right;
    const int64_t vertical = int64_t{ext.top} + ext.bottom;
    return horizontal < width && vertical < height ? ext : XwaylandFrameExtents{};
  }

  constexpr XwaylandBox
  contentBoxFromSurface(int surfaceWidth, int surfaceHeight, const XwaylandFrameExtents& advertised) {
    const XwaylandFrameExtents ext = frameExtentsForSurface(surfaceWidth, surfaceHeight, advertised);
    return {
        .x = ext.left,
        .y = ext.top,
        .width = surfaceWidth - ext.left - ext.right,
        .height = surfaceHeight - ext.top - ext.bottom,
    };
  }

  constexpr XwaylandBox
  inflateConfigureForExtents(int x, int y, int width, int height, const XwaylandFrameExtents& ext) {
    constexpr int64_t kMinInt = std::numeric_limits<int>::min();
    constexpr int64_t kMaxInt = std::numeric_limits<int>::max();
    return {
        .x = static_cast<int>(std::clamp<int64_t>(int64_t{x} - ext.left, kMinInt, kMaxInt)),
        .y = static_cast<int>(std::clamp<int64_t>(int64_t{y} - ext.top, kMinInt, kMaxInt)),
        .width = static_cast<int>(std::clamp<int64_t>(int64_t{width} + ext.left + ext.right, 0, kMaxInt)),
        .height = static_cast<int>(std::clamp<int64_t>(int64_t{height} + ext.top + ext.bottom, 0, kMaxInt)),
    };
  }

} // namespace umbriel
