#pragma once

#include "wlr.h"

#include <optional>

namespace umbriel {

  class FocusManager;
  class ScratchpadManager;
  class View;
  class Workspace;
  class WorkspaceInventory;

  // Moving windows between workspaces, on one output or across two. Focus follows as each function says; the pointer is
  // the caller's.

  // Moves `view` to `target`, activates that workspace, and focuses the view. Floats land proportionally via their
  // remembered usable-area fraction. With `follow` clear the window lands on `target` while the seat stays on the
  // source workspace. Returns whether the view left another workspace.
  bool moveWindowToWorkspace(
      View& view, Workspace& target, bool follow, ScratchpadManager& scratchpads, FocusManager& focus
  );

  // Moves the column of the focused window of `source` to `target` as one structural unit and follows it. Entering a
  // scrolling workspace towards `entering`, the column lands at the end it came in through. A floating window has no
  // column and moves alone. Returns the window focus followed, or null when nothing moved.
  View* moveColumnToWorkspace(
      Workspace& source, Workspace& target, std::optional<wlr_direction> entering, ScratchpadManager& scratchpads,
      FocusManager& focus
  );

  // Exchanges every window of two workspaces, replaying each layout's own snapshot so split trees, ratios and scroll
  // offsets arrive unchanged. The seat stays on `source`, on the focus that arrived there, or with `followFocus` stays
  // on its window. Returns that window when the seat followed it, else null.
  View* swapWindows(Workspace& source, Workspace& target, bool followFocus, FocusManager& focus);

  // Pinning a scratchpad window takes it out of the scratchpad: it returns to the workspace under the pad, keeping its
  // saved tiled state for a later unpin, and is pinned there.
  void toggleWindowPinned(View& view, ScratchpadManager& scratchpads, const WorkspaceInventory& workspaces);

} // namespace umbriel
