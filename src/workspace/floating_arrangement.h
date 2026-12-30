#pragma once

#include "config/layout.h"

struct wlr_box;

namespace umbriel {

  class PointerHold;
  class Workspace;

  // Places the ordinary floating windows of a stacking workspace where layout `mode` would tile them. The layout is a
  // temporary one; the workspace's own is never replaced or otherwise mutated. False when no window was placed. When
  // the focused window was placed and `focusedTarget` is set, it receives that window's final content box.
  bool arrangeFloatingWithLayout(
      Workspace& workspace, const PointerHold& hold, LayoutMode mode, wlr_box* focusedTarget = nullptr
  );

} // namespace umbriel
