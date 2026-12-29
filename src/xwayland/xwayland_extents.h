#pragma once

#include <cstdint>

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

  // The advertised margins, or none when they leave no content.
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

  // `ext` comes from frameExtentsForSurface, which bounds it by the surface size.
  constexpr XwaylandBox
  inflateConfigureForExtents(int x, int y, int width, int height, const XwaylandFrameExtents& ext) {
    return {
        .x = x - ext.left,
        .y = y - ext.top,
        .width = width + ext.left + ext.right,
        .height = height + ext.top + ext.bottom,
    };
  }

} // namespace umbriel
