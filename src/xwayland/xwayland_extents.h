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

  constexpr XwaylandFrameExtents sanitizeFrameExtents(int left, int right, int top, int bottom) {
    return {
        .left = std::max(0, left),
        .right = std::max(0, right),
        .top = std::max(0, top),
        .bottom = std::max(0, bottom),
    };
  }

  constexpr XwaylandBox contentBoxFromSurface(int surfaceWidth, int surfaceHeight, const XwaylandFrameExtents& ext) {
    const XwaylandFrameExtents clean = sanitizeFrameExtents(ext.left, ext.right, ext.top, ext.bottom);
    const int64_t horizontal = int64_t{clean.left} + clean.right;
    const int64_t vertical = int64_t{clean.top} + clean.bottom;
    if (surfaceWidth <= 0 || surfaceHeight <= 0 || horizontal >= surfaceWidth || vertical >= surfaceHeight) {
      return {.x = 0, .y = 0, .width = surfaceWidth, .height = surfaceHeight};
    }
    return {
        .x = clean.left,
        .y = clean.top,
        .width = surfaceWidth - clean.left - clean.right,
        .height = surfaceHeight - clean.top - clean.bottom,
    };
  }

  constexpr XwaylandBox
  inflateConfigureForExtents(int x, int y, int width, int height, const XwaylandFrameExtents& ext) {
    const XwaylandFrameExtents clean = sanitizeFrameExtents(ext.left, ext.right, ext.top, ext.bottom);
    constexpr int64_t kMinInt = std::numeric_limits<int>::min();
    constexpr int64_t kMaxInt = std::numeric_limits<int>::max();
    return {
        .x = static_cast<int>(std::clamp<int64_t>(int64_t{x} - clean.left, kMinInt, kMaxInt)),
        .y = static_cast<int>(std::clamp<int64_t>(int64_t{y} - clean.top, kMinInt, kMaxInt)),
        .width = static_cast<int>(std::clamp<int64_t>(int64_t{width} + clean.left + clean.right, 0, kMaxInt)),
        .height = static_cast<int>(std::clamp<int64_t>(int64_t{height} + clean.top + clean.bottom, 0, kMaxInt)),
    };
  }

} // namespace umbriel
