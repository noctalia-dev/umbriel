#pragma once

#include "core/animated_value.h"
#include "core/spring.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>

extern "C" {
#include <wlr/util/box.h>
}

namespace umbriel {

  // Gap between workspace thumbnails, as a fraction of the scaled row height.
  inline constexpr double kPreviewRowGapFraction = 0.1;

  // Workspace preview size and spacing in logical coordinates. Positions come
  // from projectPreviewPresentationBox, which snaps physical edges.
  struct PreviewGrid {
    double width = 0;
    double height = 0;
    double gap = 0;

    // Distance between neighbouring previews along the workspace axis.
    double step(bool horizontal) const { return (horizontal ? width : height) + gap; }
  };

  // Previews scaled by zoom; the gap scales with the workspace axis.
  inline PreviewGrid previewGrid(int outputWidth, int outputHeight, double zoom, bool horizontal) {
    PreviewGrid grid;
    grid.width = std::max(1.0, outputWidth * zoom);
    grid.height = std::max(1.0, outputHeight * zoom);
    const int axisExtent = horizontal ? outputWidth : outputHeight;
    grid.gap = kPreviewRowGapFraction * axisExtent * zoom;
    return grid;
  }

  // The logical resolution can truncate the output's final physical pixel.
  // Apply any workspace offset before rounding, including at that exact edge.
  inline double
  previewEdgePixels(double position, double extent, double scale, double outputPixels, double offset = 0.0) {
    if (position == extent && outputPixels > 0.0) {
      return std::round(outputPixels + offset * scale);
    }
    return std::round((position + offset) * scale);
  }

  // How one axis of an output maps to its preview while the zoom runs between the desktop and the overview.
  struct PreviewAxis {
    // Logical length of the output along the axis, and its physical length when known.
    double extent = 0.0;
    double outputPixels = 0.0;
    double outputScale = 1.0;
    double zoom = 1.0;
    double overviewZoom = 0.5;
  };

  // Project an output-local edge between pixel-aligned desktop and overview
  // endpoints. A half-pixel endpoint must be reached during the spring's travel,
  // rather than crossing its rounding boundary only when the spring snaps to rest.
  inline double previewZoomEdge(const PreviewAxis& axis, double position, double rowOffset = 0.0) {
    const auto& [extent, outputPixels, outputScale, zoom, overviewZoom] = axis;
    const double desktop = position + rowOffset;
    const double overview = extent / 2.0 + (desktop - extent / 2.0) * overviewZoom;
    const double progress = (1.0 - zoom) / (1.0 - overviewZoom);

    const double desktopPixels = previewEdgePixels(position, extent, outputScale, outputPixels, rowOffset);
    return std::lerp(desktopPixels, std::round(overview * outputScale), progress) / outputScale;
  }

  struct PreviewProjection {
    wlr_box outputBox{};
    double zoom = 1.0;
    double overviewZoom = 0.5;
    double outputScale = 1.0;
    int outputPixelWidth = 0;
    int outputPixelHeight = 0;
    bool horizontal = false;
  };

  // Align an endpoint in its own output's pixel grid, then return to layout coordinates.
  inline wlr_fbox alignPreviewBox(const PreviewProjection& projection, const wlr_fbox& box) {
    const wlr_box& output = projection.outputBox;
    const double scale = projection.outputScale;
    const auto x = [&](double edge) {
      return previewEdgePixels(edge - output.x, output.width, scale, projection.outputPixelWidth);
    };
    const auto y = [&](double edge) {
      return previewEdgePixels(edge - output.y, output.height, scale, projection.outputPixelHeight);
    };
    const double left = x(box.x);
    const double top = y(box.y);
    return {
        output.x + left / scale,
        output.y + top / scale,
        std::max(1.0, x(box.x + box.width) - left) / scale,
        std::max(1.0, y(box.y + box.height) - top) / scale,
    };
  }

  // Align a child at the parent's final size, then undo the parent's scale. Its edges now
  // interpolate between the same physical endpoints as the parent, even for odd insets.
  inline wlr_fbox alignPreviewChild(const wlr_box& parent, const wlr_fbox& target, double scale, const wlr_box& child) {
    const double sx = target.width * scale / parent.width;
    const double sy = target.height * scale / parent.height;
    const double left = std::round(child.x * sx);
    const double top = std::round(child.y * sy);
    return {
        left / sx,
        top / sy,
        std::max(1.0, std::round((child.x + child.width) * sx) - left) / sx,
        std::max(1.0, std::round((child.y + child.height) * sy) - top) / sy,
    };
  }

  inline wlr_box roundedPreviewBox(const wlr_fbox& box) {
    return {
        static_cast<int>(std::lround(box.x)),
        static_cast<int>(std::lround(box.y)),
        std::max(1, static_cast<int>(std::lround(box.width))),
        std::max(1, static_cast<int>(std::lround(box.height))),
    };
  }

  // Interpolation moves opposing edges independently. A resize can move the
  // far edge farther than either the origin or the size changes on its own.
  inline double previewEdgeTravel(const wlr_fbox& from, const wlr_fbox& to, double scale) {
    return scale
        * std::max({
            std::abs(to.x - from.x),
            std::abs(to.y - from.y),
            std::abs((to.x + to.width) - (from.x + from.width)),
            std::abs((to.y + to.height) - (from.y + from.height)),
        });
  }

  // Convert a non-aligned edge's rounding margin to the half-step budget used by AnimatedValue.
  // Preview progress is clamped, so the edge can only approach the target from the starting side.
  inline double previewRoundingTravel(double from, double to) {
    if (from == to) {
      return 0.0;
    }
    const double offset = to - std::round(to);
    const double margin = from < to ? 0.5 + offset : 0.5 - offset;
    return margin > 0 ? 0.5 * std::abs(to - from) / margin : std::numeric_limits<double>::infinity();
  }

  // Endpoints may belong to different outputs. A retarget starts at the last
  // presentation, which must not be snapped again mid-flight.
  inline wlr_fbox interpolatePreviewBox(const wlr_fbox& from, const wlr_fbox& to, double progress) {
    if (progress <= 0.0) {
      return from;
    }
    if (progress >= 1.0) {
      return to;
    }
    const double left = std::lerp(from.x, to.x, progress);
    const double top = std::lerp(from.y, to.y, progress);
    return {
        left,
        top,
        std::lerp(from.x + from.width, to.x + to.width, progress) - left,
        std::lerp(from.y + from.height, to.y + to.height, progress) - top,
    };
  }

  // Fit the desktop to cover a spread inset, then undo the row transform so the mirror can be laid out locally.
  // Use the physical aspect: rounding the logical output size must not crop the wallpaper at the desktop endpoint.
  inline wlr_fbox spreadWallpaperCover(const PreviewProjection& output, const wlr_box& local, const wlr_fbox& inset) {
    const double desktopWidth =
        output.outputPixelWidth > 0 ? output.outputPixelWidth / output.outputScale : output.outputBox.width;
    const double desktopHeight =
        output.outputPixelHeight > 0 ? output.outputPixelHeight / output.outputScale : output.outputBox.height;
    const double scale = std::max(inset.width / desktopWidth, inset.height / desktopHeight);
    const double width = local.width * (desktopWidth * scale / inset.width);
    const double height = local.height * (desktopHeight * scale / inset.height);
    return {(local.width - width) / 2, (local.height - height) / 2, width, height};
  }

  // The viewport starts at (0, 0) in the row. Express its visible part in source-buffer axes.
  inline wlr_fbox previewSourceCrop(const wlr_fbox& cover, const wlr_box& viewport, wl_output_transform toBuffer) {
    const wlr_fbox visible{
        -cover.x / cover.width, -cover.y / cover.height, viewport.width / cover.width, viewport.height / cover.height
    };
    wlr_fbox source{};
    wlr_fbox_transform(&source, &visible, toBuffer, 1, 1);
    // Cover fitting and flipped transforms can put an edge infinitesimally outside the texture.
    const double left = std::clamp(source.x, 0.0, 1.0);
    const double top = std::clamp(source.y, 0.0, 1.0);
    const double right = std::clamp(source.x + source.width, left, 1.0);
    const double bottom = std::clamp(source.y + source.height, top, 1.0);
    return {left, top, right - left, bottom - top};
  }

  // Project backgrounds and cards through the same output-local physical grid.
  inline wlr_fbox projectPreviewPresentationBox(
      const PreviewProjection& projection, const wlr_fbox& world, double workspaceScroll, size_t workspaceIndex
  ) {
    const wlr_box& output = projection.outputBox;
    const double row = static_cast<double>(workspaceIndex) - workspaceScroll;
    const double rowOffset =
        row * (projection.horizontal ? output.width : output.height) * (1.0 + kPreviewRowGapFraction);

    const auto axis = [&](int extent, int outputPixels) {
      return PreviewAxis{
          .extent = static_cast<double>(extent),
          .outputPixels = static_cast<double>(outputPixels),
          .outputScale = projection.outputScale,
          .zoom = projection.zoom,
          .overviewZoom = projection.overviewZoom,
      };
    };
    const PreviewAxis across = axis(output.width, projection.outputPixelWidth);
    const PreviewAxis down = axis(output.height, projection.outputPixelHeight);
    const auto x = [&](double position) {
      return output.x + previewZoomEdge(across, position - output.x, projection.horizontal ? rowOffset : 0.0);
    };
    const auto y = [&](double position) {
      return output.y + previewZoomEdge(down, position - output.y, projection.horizontal ? 0.0 : rowOffset);
    };

    const double left = x(world.x);
    const double top = y(world.y);
    return {left, top, std::max(1.0, x(world.x + world.width) - left), std::max(1.0, y(world.y + world.height) - top)};
  }

  inline bool previewRowEdgesSettled(
      const PreviewProjection& projection, const wlr_fbox& world, size_t workspaceIndex, double target, double remaining
  ) {
    const double origin = projection.horizontal ? projection.outputBox.x : projection.outputBox.y;
    const auto pixels = [&](double scroll) {
      const wlr_fbox box = projectPreviewPresentationBox(projection, world, scroll, workspaceIndex);
      const double start = projection.horizontal ? box.x : box.y;
      const double extent = projection.horizontal ? box.width : box.height;
      return std::array{
          std::round((start - origin) * projection.outputScale),
          std::round((start + extent - origin) * projection.outputScale),
      };
    };

    const auto endpoint = pixels(target);
    return pixels(target - remaining) == endpoint && pixels(target + remaining) == endpoint;
  }

  // The caller checks every participating background and card, without allocating
  // a separate list. A zoom in flight owns the edges and prevents an early finish.
  template <typename EdgesSettled>
  bool finishPreviewRowScrollSpringTail(
      AnimatedValue& scroll, const PreviewProjection& projection, bool zoomAnimating, const EdgesSettled& edgesSettled
  ) {
    if (zoomAnimating || projection.zoom < projection.overviewZoom || projection.zoom > 1.0) {
      return false;
    }

    const double target = scroll.target();
    const double remaining =
        springDisplacementBound(scroll.current(), target, scroll.velocity(), scroll.curve().spring);
    if (!std::isfinite(remaining) || !edgesSettled(target, remaining)) {
      return false;
    }

    const wlr_box& output = projection.outputBox;
    const PreviewGrid grid = previewGrid(output.width, output.height, projection.zoom, projection.horizontal);

    return scroll.finishSpringTail(grid.step(projection.horizontal) * projection.outputScale);
  }

} // namespace umbriel
