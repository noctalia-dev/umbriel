#pragma once

#include <cstdint>

namespace umbriel {

  class View;
  class Workspace;

  // Resizes of the workspace's focused window. Fractions are of the usable extent on that axis. Each returns whether it
  // changed anything, and leaves the arrange to the next frame.

  // Steps to the next size preset, wrapping at both ends.
  bool cycleWidth(Workspace& workspace, int step);
  bool cycleHeight(Workspace& workspace, int step);
  bool setWidth(Workspace& workspace, double fraction);
  bool setHeight(Workspace& workspace, double fraction);
  // Steps the current fraction by `delta`, as `stepFraction` does.
  bool modifyWidth(Workspace& workspace, double delta);
  bool modifyHeight(Workspace& workspace, double delta);
  // `edge` names the moving edge, exactly one of WLR_EDGE_LEFT/RIGHT/TOP/BOTTOM, and the opposite one stays put, so a
  // positive delta grows the window there until the size saturates. An edge the layout cannot resize changes nothing.
  bool resizeEdge(Workspace& workspace, uint32_t edge, double delta);
  // Moves a divider the focused tile shares with a neighbour, whichever tile grows, by fractions of the tiled area.
  // The divider on the side of the travel comes first, then the opposite one; an axis without either stays put.
  bool moveSplit(Workspace& workspace, double dx, double dy);

  // Splits the space either side of the edge `view` shares with `across` evenly: two scrolling columns take half the
  // viewport each, side by side; other tiles get equal sizes, keeping their combined size.
  void evenOutTiledEdge(Workspace& workspace, View& view, uint32_t edge, View& across);
  // Moves an outer edge of a scrolling tile out to the screen edge, over the empty space beyond it.
  void stretchTiledEdge(Workspace& workspace, View& view, uint32_t edge);

} // namespace umbriel
