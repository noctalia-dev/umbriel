#pragma once

#include "wlr.h"

namespace umbriel {

  class Overview;
  class PointerHold;
  class View;
  class ViewRegistry;
  class Workspace;

  // Which window focus reaches next. Every search returns null when there is none, and changes no focus.

  bool isHorizontal(wlr_direction direction);
  // -1 towards the left or top, 1 towards the right or bottom.
  int stepOf(wlr_direction direction);
  wlr_direction directionOf(bool horizontal, int step);

  // What a directional search reads besides the workspace: the order windows were focused in, what the overview hides,
  // and which window a button holds.
  struct WindowSearch {
    const ViewRegistry& recent;
    const Overview& overview;
    const PointerHold& hold;
  };

  // The window beside the focused one. Reads the layout's arranged targets, so it applies a pending arrange first.
  View* windowTowards(Workspace& workspace, wlr_direction direction, const WindowSearch& search);
  // Where the next column along the strip, or the tile beside it in a layout without columns, takes focus.
  View* windowAlongStrip(Workspace& workspace, int step);
  // The next window in the ring of tiles and floating windows, wrapping at both ends.
  View* windowInCycle(const Workspace& workspace, int step, const PointerHold& hold);
  View* firstColumnWindow(const Workspace& workspace);
  View* lastColumnWindow(const Workspace& workspace);
  // The window focused last among those floating when `from` is tiled, or tiled when it floats.
  View* recentWindowAcrossLayers(const Workspace& workspace, const View* from, const ViewRegistry& recent);
  // The window focused last on any workspace, besides `current`.
  View* recentWindowExcept(const View* current, const ViewRegistry& recent);
  View* lastMinimizedWindow(const Workspace& workspace);

} // namespace umbriel
