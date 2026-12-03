#include "view/border_ring.h"

namespace umbriel {

  BorderRing
  makeBorderRing(int contentWidth, int contentHeight, int outerRadius, int innerWidth, int outerWidth, int padding) {
    const int thickness = innerWidth + outerWidth;
    // One transparent logical pixel gives fractional outer coverage a fragment
    // to land in instead of clipping it at the scene box.
    const int renderMargin = thickness > 0 ? 1 : 0;
    const int extent = thickness + renderMargin + (padding > 0 ? padding : 0);
    const int innerRadius = nestedRadius(outerRadius, thickness);
    const int seamRadius = nestedRadius(outerRadius, outerWidth);
    return {
        .box = {-extent, -extent, contentWidth + 2 * extent, contentHeight + 2 * extent},
        .hole = {extent, extent, contentWidth, contentHeight},
        .inner = corner_radii_new(innerRadius, innerRadius, innerRadius, innerRadius),
        .seam = corner_radii_new(seamRadius, seamRadius, seamRadius, seamRadius),
        .outer = corner_radii_new(outerRadius, outerRadius, outerRadius, outerRadius),
    };
  }

  fx_corner_radii seamCorners(int radius, const FrameExtension& extension) {
    const auto corner = [radius](int first, int second) { return first > 0 || second > 0 ? 0 : radius; };
    return corner_radii_new(
        corner(extension.top, extension.left), corner(extension.top, extension.right),
        corner(extension.bottom, extension.right), corner(extension.bottom, extension.left)
    );
  }

  void squareJoinedEdge(BorderRing& ring, const ChromeFrame& frame) {
    if (frame.insideBorder) {
      return;
    }
    ring.inner = seamCorners(ring.inner.top_left, frame.extension);
    ring.seam = seamCorners(ring.seam.top_left, frame.extension);
    ring.outer = seamCorners(ring.outer.top_left, frame.extension);
  }

} // namespace umbriel
