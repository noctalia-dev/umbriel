#pragma once

// clang-format off
// See keybind_parse.cpp: <cmath> must precede the wayland chain.
#include <cmath> // IWYU pragma: keep
#include "wlr.h"
// clang-format on
#include "scene/chrome_frame.h"

namespace umbriel {

  // Raster bounds, content hole, and nested radii for a single-pass border.
  struct BorderRing {
    wlr_box box;
    wlr_box hole;
    fx_corner_radii inner;
    fx_corner_radii seam;
    fx_corner_radii outer;
  };

  // Smoothly reduces a positive outer radius without collapsing an inset contour to square.
  constexpr int nestedRadius(int radius, int inset) {
    if (radius <= 0) {
      return 0;
    }
    const int denominator = radius + inset;
    const int rounded = (radius * radius + denominator / 2) / denominator;
    return rounded > 0 ? rounded : 1;
  }

  // `padding` is transparent space around the ring that a border effect may paint into.
  BorderRing
  makeBorderRing(int contentWidth, int contentHeight, int outerRadius, int innerWidth, int outerWidth, int padding = 0);

  // `radius` on every corner but those along an edge the chrome reaches past.
  fx_corner_radii seamCorners(int radius, const FrameExtension& extension);

  // Chrome joined to the border's outside meets it along a straight edge.
  void squareJoinedEdge(BorderRing& ring, const ChromeFrame& frame);

} // namespace umbriel
