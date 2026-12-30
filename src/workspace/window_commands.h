#pragma once

#include "wlr.h"

#include <optional>

namespace umbriel {

  class Workspace;

  // Commands that move or change the workspace's focused window. Each returns whether it changed anything, and leaves
  // the arrange to the next frame. A step is negative towards the left, top or start.

  // Moves the window, not its column: into the neighboring dwindle tile, along its lane, or out of its column and into
  // the next one. A floating window goes to that edge of the usable area.
  bool moveWindowTowards(Workspace& workspace, wlr_direction direction);
  bool moveColumn(Workspace& workspace, int step);
  bool moveColumnToEnd(Workspace& workspace, int step);
  bool consumeWindow(Workspace& workspace, int step);
  // Pulls the window the neighboring column shows into the focused window's column, leaving focus alone.
  bool consumeNeighbor(Workspace& workspace, int step);
  bool expelWindow(Workspace& workspace, int step);
  bool swapInCycle(Workspace& workspace, int step);
  // Swaps the window with its neighbor on screen in that direction.
  bool swapTowards(Workspace& workspace, wlr_direction direction);

  bool centerColumn(Workspace& workspace);
  bool scrollStrip(Workspace& workspace, double distance);
  bool changeMasterCount(Workspace& workspace, int step);
  bool toggleDwindleSplit(Workspace& workspace);

  bool toggleMaximize(Workspace& workspace);
  bool toggleMaximizeToEdges(Workspace& workspace);
  bool toggleFullscreen(Workspace& workspace);
  bool toggleFloating(Workspace& workspace);

  // Shows the rows around the window as tabs, keeping it on show, or stacks its tab group again; nullopt toggles. False
  // when the layout's columns cannot be tabbed, when no tiled window is focused, or when nothing changed.
  bool setColumnTabbed(Workspace& workspace, std::optional<bool> tabbed);
  // Moves the focused tab one place among its tabs. False at either end or outside a tab group.
  bool moveTab(Workspace& workspace, int step);
  // Draws or hides the bar of the window's tab group; nullopt toggles. False outside a tab group.
  bool setTabBar(Workspace& workspace, std::optional<bool> shown);

} // namespace umbriel
