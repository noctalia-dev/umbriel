#include "workspace/drop_target.h"

#include "config/config.h"
#include "layout/dwindle.h"
#include "layout/layout.h"
#include "layout/master.h"
#include "layout/scrolling.h"
#include "output/output.h"
#include "server/server.h"
#include "view/view.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"

// clang-format off
#include <algorithm>
#include <cmath>
#include <utility>
#include "wlr.h"
// clang-format on

namespace umbriel {

  namespace {
    constexpr int kColumnHintWidth = 300;
    constexpr int kRowHintEdgeHeight = 150;
    constexpr int kRowHintMidHeight = 300;
    constexpr int kScrollingEdgeDropWidth = 32;

    struct ScrollingTarget {
      int column = 0;
      int row = -1;
    };

    struct DwindleTarget {
      View* view = nullptr;
      uint32_t edge = 0;
      int leaf = -1;
      wlr_box hint{};
    };

    // row < 0 starts the empty stack at gap index `column`.
    struct MasterTarget {
      int column = 0;
      int row = 0;
      wlr_box hint{};
    };

    wlr_box columnHintBox(
        const Workspace& workspace, const ScrollingLayout& layout, const wlr_box& usable, int gapIndex, double scroll
    ) {
      const bool v = workspace.scrollingVertical();
      const int edgePad = workspace.layoutConfig().edgePad;
      const int gap = workspace.layoutConfig().totalGap;
      const int viewportPrimary = workspace.scrollViewportExtent();
      const int columnCount = static_cast<int>(workspace.layout().columns().size());
      const int clampedGap = std::clamp(gapIndex, 0, columnCount);

      int hintPrimary = 0;
      if (columnCount == 0) {
        hintPrimary = 0;
      } else if (clampedGap <= 0) {
        hintPrimary = layout.columnX(0, viewportPrimary) - gap - kColumnHintWidth;
      } else if (clampedGap >= columnCount) {
        hintPrimary = layout.columnX(columnCount - 1, viewportPrimary)
            + layout.columnWidth(columnCount - 1, viewportPrimary)
            + gap;
      } else {
        hintPrimary = layout.columnX(clampedGap, viewportPrimary) - gap / 2 - kColumnHintWidth / 2;
      }

      const int primaryPosition =
          (v ? usable.y : usable.x) + edgePad + hintPrimary - static_cast<int>(std::lround(scroll));
      const int crossPosition = (v ? usable.x : usable.y) + edgePad;
      const int crossExtent = std::max(1, (v ? usable.width : usable.height) - 2 * edgePad);
      if (v) {
        return {
            .x = crossPosition,
            .y = primaryPosition,
            .width = crossExtent,
            .height = kColumnHintWidth,
        };
      }
      return {
          .x = primaryPosition,
          .y = crossPosition,
          .width = kColumnHintWidth,
          .height = crossExtent,
      };
    }

    wlr_box stackHintBox(
        const Workspace& workspace, const ScrollingLayout& layout, const wlr_box& usable, int columnIndex, int rowIndex,
        double scroll
    ) {
      if (columnIndex < 0 || columnIndex >= static_cast<int>(workspace.layout().columns().size())) {
        return {};
      }
      const bool v = workspace.scrollingVertical();
      const int edgePad = workspace.layoutConfig().edgePad;
      const int viewportPrimary = workspace.scrollViewportExtent();
      const Column& column = workspace.layout().columns()[static_cast<size_t>(columnIndex)];
      const int rowCount = static_cast<int>(column.views.size());
      const int row = std::clamp(rowIndex, 0, rowCount);
      const int crossOrigin = v ? usable.x : usable.y;
      const int crossExtent = v ? usable.width : usable.height;

      int hintCross = 0;
      int hintCrossExtent = 0;
      if (row == 0) {
        hintCross = crossOrigin + edgePad;
        hintCrossExtent = kRowHintEdgeHeight;
      } else if (row >= rowCount) {
        hintCross = crossOrigin + crossExtent - edgePad - kRowHintEdgeHeight;
        hintCrossExtent = kRowHintEdgeHeight;
      } else {
        const wlr_box target = workspace.layout().targetBox(column.views[static_cast<size_t>(row)]);
        const int boundary = (v ? target.x : target.y) - workspace.layoutConfig().totalGap / 2;
        hintCross = boundary - kRowHintMidHeight / 2;
        hintCrossExtent = kRowHintMidHeight;
      }

      const int primaryPosition = (v ? usable.y : usable.x)
          + edgePad
          + layout.columnX(columnIndex, viewportPrimary)
          - static_cast<int>(std::lround(scroll));
      const int primaryExtent = layout.columnWidth(columnIndex, viewportPrimary);
      if (v) {
        return {
            .x = hintCross,
            .y = primaryPosition,
            .width = hintCrossExtent,
            .height = primaryExtent,
        };
      }
      return {
          .x = primaryPosition,
          .y = hintCross,
          .width = primaryExtent,
          .height = hintCrossExtent,
      };
    }

    wlr_box clampHintBox(const wlr_box& box, const wlr_box& usable) {
      const int clampedX = std::max(box.x, usable.x);
      const int clampedY = std::max(box.y, usable.y);
      const int clampedX2 = std::min(box.x + box.width, usable.x + usable.width);
      const int clampedY2 = std::min(box.y + box.height, usable.y + usable.height);
      if (clampedX >= clampedX2 || clampedY >= clampedY2) {
        return {};
      }
      return {
          .x = clampedX,
          .y = clampedY,
          .width = clampedX2 - clampedX,
          .height = clampedY2 - clampedY,
      };
    }

    bool boxContains(const wlr_box& box, double x, double y) {
      return box.width > 0
          && box.height > 0
          && x >= box.x
          && x < box.x + box.width
          && y >= box.y
          && y < box.y + box.height;
    }

    // A tabbed dwindle tile joins a drop on its bar, or in the middle of the window. The outer quarter on each edge
    // still splits, which is the untabbed gesture.
    std::optional<TabDrop> dwindleTabJoin(
        Workspace& workspace, const DwindleLayout& layout, int column, const View* view, double worldX, double worldY
    ) {
      if (view == nullptr || column < 0 || column >= static_cast<int>(layout.columns().size())) {
        return std::nullopt;
      }
      if (layout.columns()[static_cast<size_t>(column)].tabs.groups().empty()) {
        return std::nullopt;
      }
      const std::optional<TabDrop> tab = workspace.tabs().dropSlot(column, worldX, worldY);
      if (!tab) {
        return std::nullopt;
      }
      const wlr_box box = layout.targetBox(view);
      if (!boxContains(box, worldX, worldY)) {
        return tab;
      }
      const double fx = (worldX - box.x) / static_cast<double>(box.width);
      const double fy = (worldY - box.y) / static_cast<double>(box.height);
      if (fx >= 0.25 && fx < 0.75 && fy >= 0.25 && fy < 0.75) {
        return tab;
      }
      return std::nullopt;
    }

    // The tab bar is outside the window box, so a point on it misses viewAt. The column whose bar contains it joins.
    std::optional<std::pair<int, TabDrop>> dwindleBarJoin(
        Workspace& workspace, const DwindleLayout& layout, double worldX, double worldY, const View* excludedView
    ) {
      const auto& columns = layout.columns();
      for (int column = 0; column < static_cast<int>(columns.size()); ++column) {
        const Column& leaf = columns[static_cast<size_t>(column)];
        if (leaf.tabs.groups().empty() || (leaf.views.size() == 1 && leaf.views.front() == excludedView)) {
          continue;
        }
        const std::optional<TabDrop> tab = workspace.tabs().dropSlot(column, worldX, worldY);
        if (!tab || tab->member == nullptr) {
          continue;
        }
        const View* placed = tab->member != excludedView ? tab->member : nullptr;
        if (placed == nullptr) {
          for (View* other : leaf.views) {
            if (other != excludedView) {
              placed = other;
              break;
            }
          }
        }
        if (placed != nullptr && !boxContains(layout.targetBox(placed), worldX, worldY)) {
          return std::pair<int, TabDrop>{column, *tab};
        }
      }
      return std::nullopt;
    }

    DwindleTarget
    computeDwindleTarget(const DwindleLayout& layout, double worldX, double worldY, const View* excludedView) {
      DwindleTarget result{};
      result.view = layout.viewAt(worldX, worldY, excludedView);
      if (result.view == nullptr) {
        return result;
      }
      result.leaf = layout.columnOf(result.view);
      const wlr_box targetBox = layout.targetBox(result.view);
      if (targetBox.width <= 0 || targetBox.height <= 0 || result.leaf < 0) {
        result.view = nullptr;
        return result;
      }

      const double fx = (worldX - targetBox.x) / static_cast<double>(targetBox.width);
      const double fy = (worldY - targetBox.y) / static_cast<double>(targetBox.height);
      result.hint = targetBox;
      if (std::min(fx, 1.0 - fx) <= std::min(fy, 1.0 - fy)) {
        if (fx <= 0.5) {
          result.edge = WLR_EDGE_LEFT;
          result.hint.width = targetBox.width / 2;
        } else {
          result.edge = WLR_EDGE_RIGHT;
          result.hint.x = targetBox.x + targetBox.width / 2;
          result.hint.width = targetBox.width - targetBox.width / 2;
        }
      } else if (fy <= 0.5) {
        result.edge = WLR_EDGE_TOP;
        result.hint.height = targetBox.height / 2;
      } else {
        result.edge = WLR_EDGE_BOTTOM;
        result.hint.y = targetBox.y + targetBox.height / 2;
        result.hint.height = targetBox.height - targetBox.height / 2;
      }
      return result;
    }
    bool atStripStartEdge(double primaryWorld, int primaryOrigin) {
      return primaryWorld >= static_cast<double>(primaryOrigin - kScrollingEdgeDropWidth)
          && primaryWorld <= static_cast<double>(primaryOrigin + kScrollingEdgeDropWidth);
    }

    bool atStripEndEdge(double primaryWorld, int primaryOrigin, int primaryExtent) {
      const int edge = primaryOrigin + primaryExtent;
      return primaryWorld >= static_cast<double>(edge - kScrollingEdgeDropWidth)
          && primaryWorld <= static_cast<double>(edge + kScrollingEdgeDropWidth);
    }

    ScrollingTarget computeScrollingTarget(
        const Workspace& workspace, const ScrollingLayout& layout, const wlr_box& usable, const wlr_box& visible,
        double scroll, double worldX, double worldY, const DropTargetOptions& options
    ) {
      const bool v = workspace.scrollingVertical();
      const int edgePad = workspace.layoutConfig().edgePad;
      const int totalGap = workspace.layoutConfig().totalGap;
      const int viewportPrimary = workspace.scrollViewportExtent();
      const int columnCount = static_cast<int>(layout.columns().size());
      const double primaryWorld = v ? worldY : worldX;
      const int primaryOrigin = v ? usable.y : usable.x;
      const double crossWorld = v ? worldX : worldY;
      const int crossOrigin = v ? usable.x : usable.y;
      const int crossExtent = v ? usable.width : usable.height;

      // Reserve a bounded band around the viewport's primary edges as stable
      // prepend and append targets when the strip overflows. Overview cards
      // projected beyond the viewport remain ordinary content targets.
      if (options.reserveScrollingViewportEdges && columnCount > 0 && layout.maxScroll(viewportPrimary) > 0) {
        const int visiblePrimaryOrigin = v ? visible.y : visible.x;
        const int visiblePrimaryExtent = v ? visible.height : visible.width;
        if (atStripStartEdge(primaryWorld, visiblePrimaryOrigin)) {
          return {.column = 0, .row = -1};
        }
        if (atStripEndEdge(primaryWorld, visiblePrimaryOrigin, visiblePrimaryExtent)) {
          return {.column = columnCount, .row = -1};
        }
      }

      const double layoutPrimary = primaryWorld - primaryOrigin - edgePad + scroll;

      for (int columnIndex = 0; columnIndex < columnCount; ++columnIndex) {
        const int columnPrimary = layout.columnX(columnIndex, viewportPrimary);
        const int columnExtent = layout.columnWidth(columnIndex, viewportPrimary);
        const double leadingFraction = options.endpointGapsOutsideColumns && columnIndex == 0 ? 0.0 : 0.2;
        const double trailingFraction =
            options.endpointGapsOutsideColumns && columnIndex == columnCount - 1 ? 1.0 : 0.8;
        if (layoutPrimary < columnPrimary + columnExtent * leadingFraction
            || layoutPrimary > columnPrimary + columnExtent * trailingFraction) {
          continue;
        }
        const Column& column = layout.columns()[static_cast<size_t>(columnIndex)];
        int nearestRow = 0;
        double rowDistance = std::abs(crossWorld - (crossOrigin + edgePad));
        for (int row = 1; row <= static_cast<int>(column.views.size()); ++row) {
          // Boundaries lie between units: a tab group's tabs share one box, with no boundary between them.
          if (const TabGroup* group = column.tabs.groupAt(static_cast<size_t>(row));
              group != nullptr && static_cast<size_t>(row) > group->first) {
            continue;
          }
          const wlr_box target =
              row == static_cast<int>(column.views.size()) ? wlr_box{} : layout.targetBox(column.views[row]);
          const int boundary = row == static_cast<int>(column.views.size()) ? crossOrigin + crossExtent - edgePad
                                                                            : (v ? target.x : target.y) - totalGap / 2;
          const double distance = std::abs(crossWorld - boundary);
          if (distance < rowDistance) {
            nearestRow = row;
            rowDistance = distance;
          }
        }
        return {.column = columnIndex, .row = nearestRow};
      }

      int nearestGap = 0;
      double nearestDistance = std::abs(layoutPrimary);
      for (int gap = 1; gap <= columnCount; ++gap) {
        const int boundary = gap == columnCount ? layout.columnX(gap, viewportPrimary) - totalGap
                                                : layout.columnX(gap, viewportPrimary) - totalGap / 2;
        const double distance = std::abs(layoutPrimary - boundary);
        if (distance < nearestDistance) {
          nearestGap = gap;
          nearestDistance = distance;
        }
      }
      return {.column = nearestGap, .row = -1};
    }

    MasterTarget computeMasterTarget(
        const Workspace& workspace, const MasterStackLayout& layout, const wlr_box& usable, double worldX, double worldY
    ) {
      // The first window starts the master area.
      if (layout.columns().empty()) {
        return {.hint = layout.emptyMasterBox(usable)};
      }

      // An empty stack owns its side up to the middle of the gap it would open, so a drop there starts the stack
      // instead of joining the master area that currently spans it.
      const double halfGap = workspace.layoutConfig().totalGap / 2.0;
      for (const MasterStackLayout::EmptyStack& stack : layout.emptyStacks(usable)) {
        const bool hit =
            stack.gap == 0 ? worldX < stack.box.x + stack.box.width + halfGap : worldX >= stack.box.x - halfGap;
        if (hit) {
          return {.column = stack.gap, .row = -1, .hint = stack.box};
        }
      }

      int selectedColumn = 0;
      wlr_box selectedArea{};
      double selectedDistance = 0.0;
      bool haveSelection = false;
      for (int columnIndex = 0; columnIndex < static_cast<int>(layout.columns().size()); ++columnIndex) {
        const Column& column = layout.columns()[static_cast<size_t>(columnIndex)];
        wlr_box area{};
        bool haveArea = false;
        for (const View* view : column.views) {
          const wlr_box box = layout.targetBox(view);
          if (box.width <= 0 || box.height <= 0) {
            continue;
          }
          if (!haveArea) {
            area = box;
            haveArea = true;
          } else {
            const int right = std::max(area.x + area.width, box.x + box.width);
            const int bottom = std::max(area.y + area.height, box.y + box.height);
            area.x = std::min(area.x, box.x);
            area.y = std::min(area.y, box.y);
            area.width = right - area.x;
            area.height = bottom - area.y;
          }
        }
        if (!haveArea) {
          continue;
        }

        double distance = 0.0;
        if (worldX < area.x) {
          distance = area.x - worldX;
        } else if (worldX > area.x + area.width) {
          distance = worldX - (area.x + area.width);
        }
        if (!haveSelection || distance < selectedDistance) {
          selectedColumn = columnIndex;
          selectedArea = area;
          selectedDistance = distance;
          haveSelection = true;
        }
      }
      if (!haveSelection) {
        return {};
      }

      const Column& column = layout.columns()[static_cast<size_t>(selectedColumn)];
      int nearestRow = 0;
      double nearestDistance = std::abs(worldY - selectedArea.y);
      const int rowCount = static_cast<int>(column.views.size());
      for (int row = 1; row <= rowCount; ++row) {
        const int boundary = row == rowCount
            ? selectedArea.y + selectedArea.height
            : layout.targetBox(column.views[static_cast<size_t>(row)]).y - workspace.layoutConfig().totalGap / 2;
        const double distance = std::abs(worldY - boundary);
        if (distance < nearestDistance) {
          nearestRow = row;
          nearestDistance = distance;
        }
      }

      wlr_box hint{
          .x = selectedArea.x,
          .y = selectedArea.y,
          .width = selectedArea.width,
          .height = kRowHintEdgeHeight,
      };
      if (nearestRow == rowCount) {
        hint.y = selectedArea.y + selectedArea.height - kRowHintEdgeHeight;
      } else if (nearestRow > 0) {
        const int boundary =
            layout.targetBox(column.views[static_cast<size_t>(nearestRow)]).y - workspace.layoutConfig().totalGap / 2;
        hint.y = boundary - kRowHintMidHeight / 2;
        hint.height = kRowHintMidHeight;
      }
      return {.column = selectedColumn, .row = nearestRow, .hint = hint};
    }

    // Where a tile goes back among `rows[first, end)` of its column: just after the nearest row above `at` that is
    // still in the layout, else just before the nearest one below. No neighbour when none is left.
    struct ReturnSpot {
      const View* neighbour = nullptr;
      int column = -1;
      int row = -1;
    };

    ReturnSpot returnSpot(const Layout& layout, std::span<View* const> rows, size_t at, size_t first, size_t end) {
      for (size_t i = at; i > first; --i) {
        if (const int column = layout.columnOf(rows[i - 1]); column >= 0) {
          return {.neighbour = rows[i - 1], .column = column, .row = layout.rowOf(rows[i - 1]) + 1};
        }
      }
      for (size_t i = at + 1; i < end; ++i) {
        if (const int column = layout.columnOf(rows[i]); column >= 0) {
          return {.neighbour = rows[i], .column = column, .row = layout.rowOf(rows[i])};
        }
      }
      return {};
    }

    // Puts `view` back beside the rows `heights` captured with it, found by those rows rather than by index since
    // columns and rows may have opened or closed meanwhile. A tab rejoins its group, even at its first or last row.
    bool returnBesideRows(Layout& layout, View& view, const ColumnHeights& heights) {
      const auto at = static_cast<size_t>(std::ranges::find(heights.views, &view) - heights.views.begin());
      if (const TabGroup* group = heights.tabs.groupAt(at); group != nullptr) {
        const ReturnSpot mate = returnSpot(layout, heights.views, at, group->first, group->end());
        TabbedContainers* containers = layout.tabbedContainers();
        if (mate.neighbour != nullptr
            && containers != nullptr
            && containers->insertTab(&view, mate.column, mate.row, mate.neighbour)) {
          return true;
        }
      }
      const ReturnSpot spot = returnSpot(layout, heights.views, at, 0, heights.views.size());
      if (spot.neighbour == nullptr) {
        return false;
      }
      layout.insertViewIntoColumn(&view, spot.column, spot.row);
      return true;
    }
  } // namespace
  std::optional<DropColumnWidth> captureDropColumnWidth(const Workspace& source, const View* view) {
    const ScrollingLayout* scrolling = source.scrollingLayout();
    if (scrolling == nullptr || view == nullptr) {
      return std::nullopt;
    }
    const int columnIndex = scrolling->columnOf(view);
    const auto& columns = scrolling->columns();
    if (columnIndex < 0 || columnIndex >= static_cast<int>(columns.size())) {
      return std::nullopt;
    }
    const Column& column = columns[static_cast<size_t>(columnIndex)];
    if (column.views.size() != 1) {
      return std::nullopt;
    }
    return DropColumnWidth{
        .fraction = column.savedWidthFrac > 0.0 ? column.savedWidthFrac : column.widthFrac,
        .fullWidth = column.savedWidthFrac > 0.0,
    };
  }

  void returnTile(
      Workspace& workspace, View& view, int column, int row, const std::optional<DropColumnWidth>& width,
      const ColumnHeights& heights, View* dwindleTabAnchor
  ) {
    Layout& layout = workspace.layout();
    if (workspace.layoutMode() == LayoutMode::Stacking) {
      workspace.layoutAttach(&view);
    } else if (width.has_value()) {
      layout.insertView(&view, column);
      const int inserted = layout.columnOf(&view);
      layout.setWidthFraction(inserted, width->fraction);
      if (width->fullWidth) {
        layout.toggleFullWidth(inserted);
      }
      view.setMaximizedState(width->fullWidth);
    } else if (workspace.dwindleLayout() != nullptr) {
      // A tab pulled off its bar comes back into that group. An ordinary tile returns to its flat gap.
      TabbedContainers* containers = layout.tabbedContainers();
      if (dwindleTabAnchor == nullptr
          || containers == nullptr
          || !containers->insertTab(&view, column, std::max(row, 0), dwindleTabAnchor)) {
        layout.insertView(&view, column);
      }
    } else if (!heights.views.empty()) {
      // With none of its rows left, its column has gone, so it opens a column of its own there.
      if (!returnBesideRows(layout, view, heights)) {
        layout.insertView(&view, column);
      }
    } else if (row >= 0) {
      layout.insertViewIntoColumn(&view, column, row);
    } else {
      layout.insertView(&view, column);
    }
  }

  ColumnHeights captureColumnHeights(const Workspace& workspace, const View& view) {
    const ScrollingLayout* scrolling = workspace.scrollingLayout();
    const int columnIndex = scrolling != nullptr ? scrolling->columnOf(&view) : -1;
    if (columnIndex < 0) {
      return {};
    }
    const Column& column = scrolling->columns()[static_cast<size_t>(columnIndex)];
    return {
        .workspace = &workspace,
        .column = columnIndex,
        .views = column.views,
        .tabs = column.tabs,
        .weights = column.heightWeights,
        .topGapWeight = column.topGapWeight,
        .bottomGapWeight = column.bottomGapWeight,
    };
  }

  void restoreColumnHeights(Workspace& workspace, const View& view, const ColumnHeights& heights, bool animate) {
    ScrollingLayout* scrolling = workspace.scrollingLayout();
    const int columnIndex = scrolling != nullptr ? scrolling->columnOf(&view) : -1;
    // A lone row has no other rows to tell its column from any other, so its column must be where it was.
    if (columnIndex < 0
        || &workspace != heights.workspace
        || (heights.views.size() == 1 && columnIndex != heights.column)) {
      return;
    }
    const Column& column = scrolling->columns()[static_cast<size_t>(columnIndex)];
    if (column.views != heights.views || column.tabs != heights.tabs) {
      return;
    }
    for (size_t row = 0; row < heights.weights.size(); ++row) {
      scrolling->setHeightWeight(columnIndex, static_cast<int>(row), heights.weights[row]);
    }
    scrolling->setTopGapWeight(columnIndex, heights.topGapWeight);
    scrolling->setBottomGapWeight(columnIndex, heights.bottomGapWeight);
    workspace.markArrange(animate);
  }

  DropTarget computeDropTarget(
      Workspace& workspace, double worldX, double worldY, const View* excludedView, const DropTargetOptions& options
  ) {
    DropTarget result{.workspace = &workspace};
    if (workspace.group() == nullptr || workspace.group()->output() == nullptr) {
      return result;
    }
    const wlr_box visible = workspace.usableArea();
    const wlr_box usable = workspace.tiledArea();
    if (usable.width <= 0 || usable.height <= 0) {
      return result;
    }

    if (workspace.layoutMode() == LayoutMode::Stacking) {
      // Floating workspaces offer no tiled drop target or hint.
      return result;
    }
    // Layout mode is a genuine policy fork here. Each layout wants different
    // drop targets and hint shapes.
    if (DwindleLayout* dwindle = workspace.dwindleLayout()) {
      const DwindleTarget target = computeDwindleTarget(*dwindle, worldX, worldY, excludedView);
      result.column = target.leaf >= 0 ? target.leaf : static_cast<int>(workspace.layout().columns().size());
      result.view = target.view;
      result.edge = target.edge;
      if (target.view != nullptr && target.edge != 0) {
        result.hintBox = target.hint;
        if (const std::optional<TabDrop> joined =
                dwindleTabJoin(workspace, *dwindle, target.leaf, target.view, worldX, worldY)) {
          result.row = joined->row;
          result.tab = joined->member;
          result.edge = 0;
          result.hintBox = joined->hint;
        }
      } else if (
          const std::optional<std::pair<int, TabDrop>> bar =
              dwindleBarJoin(workspace, *dwindle, worldX, worldY, excludedView)
      ) {
        result.column = bar->first;
        result.row = bar->second.row;
        result.tab = bar->second.member;
        result.edge = 0;
        result.hintBox = bar->second.hint;
        for (View* candidate : dwindle->columns()[static_cast<size_t>(bar->first)].views) {
          if (candidate != excludedView) {
            result.view = candidate;
            break;
          }
        }
      } else if (dwindle->columns().empty()) {
        // The first window takes the whole area.
        result.hintBox = dwindle->contentArea(usable);
      }
    } else if (const MasterStackLayout* master = workspace.masterLayout()) {
      const MasterTarget target = computeMasterTarget(workspace, *master, usable, worldX, worldY);
      result.column = target.column;
      result.row = target.row;
      result.hintBox = target.hint;
    } else if (const ScrollingLayout* scrolling = workspace.scrollingLayout()) {
      const ScrollingLayout& layout = *scrolling;
      const double scroll = layout.scroll();
      const ScrollingTarget target =
          computeScrollingTarget(workspace, layout, usable, visible, scroll, worldX, worldY, options);
      result.column = target.column;
      result.row = target.row;
      if (target.row >= 0) {
        result.hintBox = stackHintBox(workspace, layout, usable, target.column, target.row, scroll);
      } else {
        const bool v = workspace.scrollingVertical();
        const double primaryWorld = v ? worldY : worldX;
        const int primaryOrigin = v ? visible.y : visible.x;
        const int primaryExtent = v ? visible.height : visible.width;
        const int edgePad = workspace.layoutConfig().edgePad;
        if (options.reserveScrollingViewportEdges
            && target.column == 0
            && !layout.columns().empty()
            && atStripStartEdge(primaryWorld, primaryOrigin)) {
          result.hintBox = v
              ? wlr_box{
                    .x = usable.x + edgePad,
                    .y = visible.y,
                    .width = std::max(1, usable.width - 2 * edgePad),
                    .height = kColumnHintWidth,
                }
              : wlr_box{
                    .x = visible.x,
                    .y = usable.y + edgePad,
                    .width = kColumnHintWidth,
                    .height = std::max(1, usable.height - 2 * edgePad),
                };
        } else if (
            options.reserveScrollingViewportEdges
            && target.column == static_cast<int>(layout.columns().size())
            && atStripEndEdge(primaryWorld, primaryOrigin, primaryExtent)
        ) {
          result.hintBox = v
              ? wlr_box{
                    .x = usable.x + edgePad,
                    .y = visible.y + visible.height - kColumnHintWidth,
                    .width = std::max(1, usable.width - 2 * edgePad),
                    .height = kColumnHintWidth,
                }
              : wlr_box{
                    .x = visible.x + visible.width - kColumnHintWidth,
                    .y = usable.y + edgePad,
                    .width = kColumnHintWidth,
                    .height = std::max(1, usable.height - 2 * edgePad),
                };
        } else {
          result.hintBox = columnHintBox(workspace, layout, usable, target.column, scroll);
        }
      }
    } else {
      result.column = static_cast<int>(workspace.layout().columns().size());
    }

    // Tabs share one box, so a drop over a tab group's bar or middle picks its place among the tabs rather than a row
    // boundary.
    if (result.row >= 0) {
      if (const std::optional<TabDrop> tab = workspace.tabs().dropSlot(result.column, worldX, worldY)) {
        result.row = tab->row;
        result.tab = tab->member;
        result.hintBox = tab->hint;
      }
    }

    if (options.clipHintToUsable) {
      result.hintBox = clampHintBox(result.hintBox, visible);
    }
    return result;
  }

  void applyDrop(
      Server& server, View& view, Workspace& target, const DropTarget& drop, const DropColumnWidth* columnWidth,
      bool animate
  ) {
    // A scratchpad window drops only into its own scratchpad's layout.
    if (server.scratchpadManager() != nullptr
        && server.scratchpadManager()->contains(&view)
        && &target != view.workspace()) {
      return;
    }
    if (target.layoutMode() == LayoutMode::Stacking) {
      view.floatForStackingLayout();
      view.moveToWorkspace(&target);
      target.markArrange(animate);
      server.focusView(&view, FocusReason::DragDrop);
      return;
    }
    const auto restoreSceneParent = [&view, &target] {
      const bool fullscreen = view.currentFullscreen() || view.scheduledFullscreen();
      view.setSceneParent(fullscreen ? target.fullscreenTree() : target.viewLayer(true));
    };
    // Policy fork again: a dwindle drop splits a leaf, or joins a tab group when the pointer was on its bar or
    // middle. Other layouts use the generic column and row insertion interface.
    if (DwindleLayout* dwindle = target.dwindleLayout()) {
      const bool splitDrop =
          drop.view != nullptr && drop.view != &view && drop.edge != 0 && dwindle->columnOf(drop.view) >= 0;
      const bool joinDrop = drop.tab != nullptr && drop.row >= 0 && drop.edge == 0;
      const View* member = drop.tab;
      int row = drop.row;
      if (joinDrop) {
        const int group = dwindle->columnOf(member);
        if (group >= 0 && group < static_cast<int>(dwindle->columns().size())) {
          const std::vector<View*>& views = dwindle->columns()[static_cast<size_t>(group)].views;
          const auto from = std::ranges::find(views, &view);
          if (from != views.end() && static_cast<int>(from - views.begin()) < row) {
            --row;
          }
          if (member == &view) {
            member = nullptr;
            for (View* other : views) {
              if (other != &view) {
                member = other;
                break;
              }
            }
          }
        }
      }
      if (view.workspace() != &target) {
        // Auto-attach would split the focused leaf and send a stale configure
        // before the explicit placement below.
        view.moveToWorkspace(&target, /*attachToLayout=*/false);
        target.exitFullscreenForIncomingView(&view);
      } else {
        dwindle->removeView(&view);
      }
      if (!(joinDrop && member != nullptr && dwindle->insertTab(&view, std::max(0, drop.column), row, member))) {
        if (splitDrop) {
          dwindle->insertViewSplitOnView(&view, drop.view, drop.edge);
        } else {
          dwindle->insertView(&view, static_cast<int>(dwindle->columns().size()));
        }
      }
      restoreSceneParent();
      target.markArrange(animate);
      server.focusView(&view, FocusReason::DragDrop);
      return;
    }

    if (view.workspace() != &target) {
      view.moveToWorkspace(&target, /*attachToLayout=*/false);
      target.exitFullscreenForIncomingView(&view);
    } else {
      target.layout().removeView(&view);
    }
    TabbedContainers* containers = target.layout().tabbedContainers();
    const bool joinedTabs = drop.row >= 0
        && drop.tab != nullptr
        && containers != nullptr
        && containers->insertTab(&view, std::max(0, drop.column), drop.row, drop.tab);
    if (drop.row >= 0) {
      if (!joinedTabs) {
        target.layout().insertViewIntoColumn(&view, std::max(0, drop.column), drop.row);
      }
    } else if (
        MasterStackLayout* master = target.masterLayout(); master == nullptr || !master->openStack(&view, drop.column)
    ) {
      target.layout().insertView(&view, std::max(0, drop.column));
      if (columnWidth != nullptr) {
        const int column = target.layout().columnOf(&view);
        target.layout().setWidthFraction(column, columnWidth->fraction);
        if (columnWidth->fullWidth) {
          target.layout().toggleFullWidth(column);
        }
        view.setMaximizedState(columnWidth->fullWidth);
      }
    }
    restoreSceneParent();
    target.markArrange(animate);
    server.focusView(&view, FocusReason::DragDrop);
  }

  void rebuildTabGroup(View& view, Workspace& workspace, std::span<View* const> tabs, std::optional<bool> bar) {
    Layout& layout = workspace.layout();
    const int column = layout.columnOf(&view);
    // A window that landed on its own becomes a group of one, which the other tabs then join.
    if (column >= 0 && tabGroupOf(layout.columns()[static_cast<size_t>(column)], &view) == nullptr) {
      if (ScrollingLayout* scrolling = workspace.scrollingLayout()) {
        ColumnTabs groups = scrolling->columns()[static_cast<size_t>(column)].tabs;
        const auto row = static_cast<size_t>(scrolling->rowOf(&view));
        groups.form(row, 1, row, bar);
        scrolling->adoptTabs(column, groups);
      } else if (DwindleLayout* dwindle = workspace.dwindleLayout()) {
        // A split drop lands an ordinary tile. Tab it before the other windows join, and keep a bar the group had
        // chosen.
        dwindle->setTabbed(&view, true);
        if (bar.has_value()) {
          dwindle->setTabBar(&view, bar);
        }
      }
    }
    TabbedContainers* containers = layout.tabbedContainers();
    const auto self = std::ranges::find(tabs, &view);
    const bool grouped = containers != nullptr
        && self != tabs.end()
        && column >= 0
        && tabGroupOf(layout.columns()[static_cast<size_t>(column)], &view) != nullptr;
    for (auto tab = tabs.begin(); tab != tabs.end(); ++tab) {
      if (*tab == &view) {
        continue;
      }
      if ((*tab)->workspace() != &workspace) {
        (*tab)->moveToWorkspace(&workspace, /*attachToLayout=*/false);
      }
      // Earlier tabs go in just before `view` and later ones after it, so the group keeps its order.
      const int row = layout.rowOf(&view) + static_cast<int>(tab < self ? 0 : tab - self);
      if (!grouped || !containers->insertTab(*tab, column, row, &view)) {
        (*tab)->setTabHidden(false);
        workspace.layoutAttach(*tab);
      }
    }
    workspace.markArrange(true);
  }

  void returnTabGroup(View& shown, std::span<View* const> tabs, std::optional<bool> bar, const TabGroupHome& home) {
    Workspace& workspace = *shown.workspace();
    Layout& layout = workspace.layout();
    shown.setTabHidden(false);
    if (home.row >= 0) {
      layout.insertViewIntoColumn(&shown, home.column, home.row);
    }
    if (const int column = layout.columnOf(&shown); column >= 0) {
      if (ScrollingLayout* scrolling = workspace.scrollingLayout()) {
        scrolling->setHeightWeight(column, scrolling->rowOf(&shown), home.weight);
      }
    } else {
      // A group that filled its column, or whose column has gone since, comes back as a column of its own.
      layout.insertView(&shown, home.column);
      if (home.width) {
        const int inserted = layout.columnOf(&shown);
        layout.setWidthFraction(inserted, home.width->fraction);
        if (home.width->fullWidth) {
          layout.toggleFullWidth(inserted);
        }
        shown.setMaximizedState(home.width->fullWidth);
      }
    }
    rebuildTabGroup(shown, workspace, tabs, bar);
  }

  LiftedTabGroup liftDwindleTabGroup(Workspace& workspace, DwindleLayout& dwindle, View& view) {
    const int columnIndex = dwindle.columnOf(&view);
    if (columnIndex < 0 || columnIndex >= static_cast<int>(dwindle.columns().size())) {
      return {};
    }
    const Column& column = dwindle.columns()[static_cast<size_t>(columnIndex)];
    const TabGroup* group = tabGroupOf(column, &view);
    if (group == nullptr) {
      return {};
    }
    // Copy first. Detaching rebuilds the column list and drops this reference.
    const std::vector<View*> members(
        column.views.begin() + static_cast<std::ptrdiff_t>(group->first),
        column.views.begin() + static_cast<std::ptrdiff_t>(group->end())
    );
    const std::optional<bool> bar = group->bar;
    const bool wholeColumn = column.views.size() == group->count;
    const int row = wholeColumn ? -1 : dwindle.rowOf(&view);
    for (View* tab : members) {
      if (tab != &view) {
        workspace.layoutDetach(tab);
        tab->setTabHidden(true);
      }
    }
    return {
        .tabs = members,
        .bar = bar,
        .home = {.column = columnIndex, .row = row, .weight = 1.0, .width = std::nullopt},
    };
  }

  LiftedTabGroup liftTabGroup(Workspace& workspace, View& view) {
    if (DwindleLayout* dwindle = workspace.dwindleLayout()) {
      return liftDwindleTabGroup(workspace, *dwindle, view);
    }
    const ScrollingLayout* scrolling = workspace.scrollingLayout();
    const int columnIndex = scrolling != nullptr ? scrolling->columnOf(&view) : -1;
    if (columnIndex < 0) {
      return {};
    }
    const Column& column = scrolling->columns()[static_cast<size_t>(columnIndex)];
    const TabGroup* group = tabGroupOf(column, &view);
    if (group == nullptr) {
      return {};
    }
    const auto first = column.views.begin() + static_cast<std::ptrdiff_t>(group->first);
    LiftedTabGroup lifted{
        .tabs = {first, first + static_cast<std::ptrdiff_t>(group->count)}, .bar = group->bar, .home = {}
    };
    for (View* tab : lifted.tabs) {
      if (tab != &view) {
        workspace.layoutDetach(tab);
        tab->setTabHidden(true);
      }
    }
    // Alone in its column now, the dragged tab owns the width a group filling that column had.
    const int row = scrolling->rowOf(&view);
    lifted.home = {
        .column = columnIndex,
        .row = column.views.size() > 1 ? row : -1,
        .weight = scrolling->heightWeight(columnIndex, row),
        .width = captureDropColumnWidth(workspace, &view),
    };
    return lifted;
  }

  void landTabGroup(View& view, const LiftedTabGroup& lifted, bool closing) {
    Workspace* landed = view.workspace();
    const bool placed = landed != nullptr && landed->layout().columnOf(&view) >= 0;
    if (placed && (landed->scrollingLayout() != nullptr || landed->dwindleLayout() != nullptr)) {
      rebuildTabGroup(view, *landed, lifted.tabs, lifted.bar);
    } else if (!placed && !closing && view.tiled()) {
      returnTabGroup(view, lifted.tabs, lifted.bar, lifted.home);
    } else {
      std::vector<View*> rest = lifted.tabs;
      const auto dragged = std::ranges::find(rest, &view) - rest.begin();
      std::erase(rest, &view);
      if (!rest.empty()) {
        View& shown = *rest[static_cast<size_t>(std::max<std::ptrdiff_t>(0, dragged - 1))];
        returnTabGroup(shown, rest, lifted.bar, lifted.home);
      }
    }
  }

} // namespace umbriel
