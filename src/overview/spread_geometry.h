#pragma once

#include <cstddef>
#include <span>
#include <vector>

namespace umbriel {

  // All coordinates are logical layout coordinates, including origins on other outputs or virtual workspaces.
  struct SpreadBox {
    double x = 0;
    double y = 0;
    double width = 0;
    double height = 0;
  };

  struct SpreadLayout {
    // Available content cells, indexed by window. Each window fits inside its cell without changing its aspect.
    std::vector<SpreadBox> cells;
    // Window indices in visual row order, independent of workspace enumeration and stacking order.
    std::vector<size_t> order;
    size_t columns = 0;
  };

  SpreadBox spreadWallpaperBox(SpreadBox output, SpreadBox usable, std::span<const SpreadBox> windows, double progress);

  SpreadBox spreadOrigin(SpreadBox window, SpreadBox output, double workspaceDelta, bool horizontal);
  SpreadBox spreadFit(SpreadBox window, SpreadBox cell);
  SpreadBox spreadInterpolate(SpreadBox origin, SpreadBox target, double progress);
  SpreadLayout spreadLayout(SpreadBox usable, std::span<const SpreadBox> origins);

  // Distribute windows to their owner output, or gather them onto the invoking output.
  SpreadLayout spreadLayoutOnOutputs(
      std::span<const SpreadBox> outputs, std::span<const SpreadBox> origins, std::span<const size_t> owners,
      size_t invoking, bool gather
  );
  size_t spreadNeighbor(std::span<const SpreadBox> cells, size_t current, int dx, int dy);

  struct SpreadStripTile {
    SpreadBox thumb; // the workspace miniature, at the output's aspect
    SpreadBox label; // the name line under it, as wide as the thumb
  };
  // The spread's workspace strip on one output: one tile per workspace in group order, and the usable box left for
  // the grid. `aspect` is the output's width over height. `horizontal` is the output's workspace axis: a row along the
  // top edge when true, otherwise a column along the left edge. No tiles and the whole box when the strip cannot fit.
  struct SpreadStrip {
    std::vector<SpreadStripTile> tiles;
    SpreadBox remaining;
  };
  // `stripScale` multiplies the built-in miniature size (the 90px row height / 160px column width at 1.0); the strip
  // still shrinks to fit every workspace and is dropped when it no longer fits.
  SpreadStrip spreadStrip(SpreadBox usable, double aspect, size_t count, bool horizontal, double stripScale = 1.0);

} // namespace umbriel
