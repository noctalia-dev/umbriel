#include "scene/border_ring.h"

namespace umbriel {

  BorderRing makeBorderRing(
      int contentWidth, int contentHeight, int outerRadius, float innerWidth, float outerWidth, int padding
  ) {
    const float thickness = innerWidth + outerWidth;
    // One transparent logical pixel gives fractional outer coverage a fragment
    // to land in instead of clipping it at the scene box.
    const int renderMargin = thickness > 0.0F ? 1 : 0;
    const int extent = static_cast<int>(std::ceil(thickness)) + renderMargin + (padding > 0 ? padding : 0);
    const int innerRadius = nestedRadius(outerRadius, static_cast<int>(std::lround(thickness)));
    const int seamRadius = nestedRadius(outerRadius, static_cast<int>(std::lround(outerWidth)));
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

  fx_corner_radii borderCorners(int radius, const ChromeFrame& frame) {
    return frame.insideBorder ? corner_radii_all(radius) : seamCorners(radius, frame.extension);
  }

  BorderRing makeFrameRing(
      int contentWidth, int contentHeight, const ChromeFrame& frame, int outerRadius, float innerWidth,
      float outerWidth, int padding
  ) {
    const FrameExtension wrapped = frame.borderExtension();
    BorderRing ring = makeBorderRing(
        contentWidth + wrapped.left + wrapped.right, contentHeight + wrapped.top + wrapped.bottom, outerRadius,
        innerWidth, outerWidth, padding
    );
    ring.box.x -= wrapped.left;
    ring.box.y -= wrapped.top;
    ring.inner = borderCorners(ring.inner.top_left, frame);
    ring.seam = borderCorners(ring.seam.top_left, frame);
    ring.outer = borderCorners(ring.outer.top_left, frame);
    return ring;
  }

  clipped_region
  frameClip(const ViewChromeGeometry& geometry, const FrameExtension& extension, int outset, int x, int y) {
    const auto zoomed = [&geometry](int value) { return static_cast<int>(std::lround(value * geometry.zoom)); };
    const int radius = zoomed(nestedRadius(geometry.cornerRadius, geometry.borderInset - outset));
    if (radius <= 0) {
      return {};
    }
    const int left = zoomed(geometry.contentX - extension.left - outset);
    const int top = zoomed(geometry.contentY - extension.top - outset);
    const int right = zoomed(geometry.contentX + geometry.contentWidth + extension.right + outset);
    const int bottom = zoomed(geometry.contentY + geometry.contentHeight + extension.bottom + outset);
    return {
        .area = {left - x, top - y, right - left, bottom - top},
        .corners = corner_radii_all(radius),
        .inside = true,
    };
  }

} // namespace umbriel
