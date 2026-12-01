#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

extern "C" {
#include <wlr/util/box.h>
}

namespace umbriel {

  class Server;
  class View;
  class Workspace;

  struct DropColumnWidth {
    double fraction = 0.5;
    bool fullWidth = false;
  };

  struct DropTargetOptions {
    bool clipHintToUsable = true;
    bool reserveScrollingViewportEdges = true;
    bool endpointGapsOutsideColumns = false;
    // Enable the opt-in parked move and centre swap (`layout.drag_move_swap`).
    bool dragMoveSwap = false;
  };
  // Captures the width owned by a single-view scrolling column before a drag
  // detaches it. Stacked views do not own their destination column width.
  std::optional<DropColumnWidth> captureDropColumnWidth(const Workspace& source, const View* view);

  // Where a dragged tile would land, plus the world-space hint rectangle. Scrolling: row >= 0 inserts into column
  // `column` at that row; row < 0 opens a new column at gap index `column`. Master: as scrolling, except row < 0 starts
  // the empty stack at gap index `column`. Dwindle: `view`/`edge` name a directional split. In a tiled layout,
  // `view`/`swap` name a direct exchange with the hovered view; when there is no splittable leaf they are null/0 and
  // `column` falls back to the append index. A zero-sized hintBox means "draw nothing". `unchanged` means the pointer
  // never left the dragged tile, so release must not reorder anything.
  struct DropTarget {
    Workspace* workspace = nullptr;
    int column = -1;
    int row = -1;
    // A member of the tab group the row joins, else null for a standalone row.
    const View* tab = nullptr;
    View* view = nullptr;
    uint32_t edge = 0;
    // Scrolling/master side insertion: the visible view on the far side of the hint and the side to insert on.
    // Release resolves it after removing the source so the raw index shift cannot move the drop to another gap.
    View* anchor = nullptr;
    uint32_t anchorEdge = 0;
    // The centre hint means exchange the dragged tile with `view` instead of splitting around it.
    bool swap = false;
    bool unchanged = false;
    wlr_box hintBox{};
  };

  // `worldX`/`worldY` are layout coordinates. The normal cursor path clips the hint to the output's usable area and
  // reserves its viewport edges. A projected overview path can preserve the hint until after applying its own output
  // bounds and use only the scrolling strip's content-space targets.
  DropTarget computeDropTarget(
      Workspace& workspace, double worldX, double worldY, const View* excludedView, const DropTargetOptions& options
  );

  // Inserts `view` at `drop` and focuses it. `columnWidth` restores a detached scrolling column when the drop opens a
  // new column; stack drops retain the destination column's width. The caller has already detached `view`.
  void applyDrop(
      Server& server, View& view, Workspace& target, const DropTarget& drop, const DropColumnWidth* columnWidth,
      bool animate
  );

  // Puts the detached tabs of `view`'s former group back around it on `workspace`, where `view` already sits. `tabs`
  // is the whole group in row order, `view` among them. Tabs the layout cannot group arrive as ordinary windows.
  void rebuildTabGroup(View& view, Workspace& workspace, std::span<View* const> tabs, std::optional<bool> bar);

  // Where a lifted tab group sat: rows from `row` of `column`, `weight` high, or, when `row` is negative, a column of
  // its own at gap `column`, `width` wide.
  struct TabGroupHome {
    int column = -1;
    int row = -1;
    double weight = 1.0;
    std::optional<DropColumnWidth> width;
  };

  // Puts the detached `tabs` of a lifted group back at `home` on `shown`'s workspace, as a group showing `shown`.
  void returnTabGroup(View& shown, std::span<View* const> tabs, std::optional<bool> bar, const TabGroupHome& home);

  // A tab group lifted off its scrolling column while one of its tabs is dragged. `tabs` is the whole group in row
  // order, the dragged tab among them.
  struct LiftedTabGroup {
    std::vector<View*> tabs;
    std::optional<bool> bar;
    TabGroupHome home;
  };

  // Detaches and hides the other tabs of `view`'s group so a drag of `view` carries them. Empty when `view` is not a
  // tab in a scrolling column.
  [[nodiscard]] LiftedTabGroup liftTabGroup(Workspace& workspace, View& view);

  // Regroups `lifted` once the drag of `view` ends: around `view` in the scrolling column it landed in, all back home
  // when the drag was cancelled, else back home without `view`, showing the tab before it as a closed tab would.
  void landTabGroup(View& view, const LiftedTabGroup& lifted, bool closing);

} // namespace umbriel
