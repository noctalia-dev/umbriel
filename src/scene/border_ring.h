#pragma once

// clang-format off
// See chord.cpp: <cmath> must precede the wayland chain.
#include <cmath> // IWYU pragma: keep
#include "wlr.h"
// clang-format on
#include "scene/chrome_attachment.h"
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

  // What a window's border measures.
  struct BorderMetrics {
    int outerRadius = 0;
    float innerWidth = 0.0F;
    float outerWidth = 0.0F;
    // Transparent space around the ring that a border effect may paint into.
    int padding = 0;
  };

  BorderRing makeBorderRing(int contentWidth, int contentHeight, const BorderMetrics& border);

  // `radius` on every corner but those along an edge the chrome reaches past.
  fx_corner_radii seamCorners(int radius, const FrameExtension& extension);

  // `radius` on the corners a border rounds: all but those it joins chrome at.
  fx_corner_radii borderCorners(int radius, const ChromeFrame& frame);

  // The ring around content at the origin and the chrome it shares its border with.
  BorderRing makeFrameRing(int contentWidth, int contentHeight, const ChromeFrame& frame, const BorderMetrics& border);

  // The rounded frame around a view's content and chrome, `outset` pixels into its border, for a node at `x`, `y`.
  clipped_region
  frameClip(const ViewChromeGeometry& geometry, const FrameExtension& extension, int outset, int x, int y);

} // namespace umbriel
