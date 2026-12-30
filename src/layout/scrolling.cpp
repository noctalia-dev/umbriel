#include "layout/scrolling.h"

#include "config/layout.h"
#include "layout/scrolling_resize.h"

#include <algorithm>
#include <cmath>
#include <utility>

extern "C" {
#include <wlr/util/box.h>
#include <wlr/util/edges.h>
}

namespace umbriel {

  bool ScrollingLayout::vertical() const { return m_config->scrolling.direction == ScrollingDirection::Vertical; }

  column_stack::Space ScrollingLayout::stackSpace() const {
    return {.cross = m_lastAvailableCross, .gap = m_config->totalGap};
  }

  int ScrollingLayout::columnOf(const View* view) const { return columnHolding(m_columns, view); }

  int ScrollingLayout::rowOf(const View* view) const {
    const int column = columnOf(view);
    const std::optional<size_t> row = column >= 0 ? rowHolding(at(column), view) : std::nullopt;
    return row ? static_cast<int>(*row) : -1;
  }

  LayoutCapture ScrollingLayout::captureState() const { return captureStateForViewport(m_lastViewportPrimary); }

  LayoutCapture ScrollingLayout::captureStateForViewport(int viewportPrimary) const {
    return captureStrip(strip(viewportPrimary), m_scroll);
  }

  bool ScrollingLayout::restoreState(const LayoutSnapshot& base, std::span<const LayoutMember> members) {
    if (!m_columns.empty()) {
      m_restore.reset();
      return false;
    }
    std::optional<std::vector<Column>> columns = m_restore.rebuildColumns(base, members, m_scroll);
    if (!columns) {
      return false;
    }
    m_columns = std::move(*columns);
    m_targets.clear();
    m_lastAvailableCross = 0;
    return true;
  }

  void
  ScrollingLayout::restoreSnapshotViewport(const LayoutSnapshot& base, int viewportPrimary, bool geometryUnchanged) {
    m_restore.restoreViewport(base, strip(std::max(1, viewportPrimary)), m_scroll, geometryUnchanged);
  }

  double ScrollingLayout::steppableWidthFraction(int columnIndex, int viewportPrimary) const {
    const double stored = widthFraction(columnIndex);
    if (!contains(columnIndex) || viewportCover(at(columnIndex), *this)) {
      return stored;
    }
    const int width = columnWidth(columnIndex, viewportPrimary);
    // Slot rounding moves an unclamped column by a pixel; keep the stored fraction exact there.
    if (std::abs(width - fractionalWidth(viewportPrimary, stored)) <= 1) {
      return stored;
    }
    const int gap = m_config->totalGap;
    return static_cast<double>(width + gap) / static_cast<double>(std::max(1, viewportPrimary) + gap);
  }

  bool ScrollingLayout::setWidthFromPixels(int columnIndex, int viewportPrimary, int width) {
    if (!contains(columnIndex)) {
      return false;
    }
    const int gap = m_config->totalGap;
    Column& column = at(columnIndex);
    // No 0.1 floor on purpose: a pixel rule may ask for a sliver below it (the fractional setter would clamp), but
    // the wide ceiling still bounds a runaway px value.
    column.widthFrac = std::min(
        static_cast<double>(std::max(1, width) + gap) / static_cast<double>(std::max(1, viewportPrimary) + gap),
        kMaxWideFraction
    );
    clearFullWidthState(columnIndex);
    return true;
  }

  bool ScrollingLayout::widthMaximized(int columnIndex) const {
    return contains(columnIndex) && at(columnIndex).savedWidthFrac > 0.0;
  }

  bool ScrollingLayout::isFullWidth(int columnIndex) const {
    return contains(columnIndex) && columnFullWidth(at(columnIndex), *this);
  }

  void ScrollingLayout::insertView(View* view, int columnIndex) {
    if (view == nullptr || columnOf(view) >= 0) {
      return;
    }
    const int index = std::clamp(columnIndex, 0, static_cast<int>(m_columns.size()));
    const double fraction = m_config->scrolling.defaultExtentFraction.value_or(0.5);
    m_columns.insert(m_columns.begin() + index, column_stack::single(view, fraction, opensTabbed()));
  }

  void ScrollingLayout::insertViewIntoColumn(View* view, int columnIndex, int rowIndex) {
    if (view == nullptr || columnOf(view) >= 0 || !contains(columnIndex)) {
      return;
    }
    Column& column = at(columnIndex);
    const auto row = static_cast<size_t>(std::clamp(rowIndex, 0, static_cast<int>(column.views.size())));
    // A row landing strictly inside a tab group becomes one of its tabs and adds no unit to claim space for.
    const TabGroup* around = column.tabs.groupAt(row);
    const bool joins = around != nullptr && row > around->first;
    const double insertedWeight = joins ? 1.0 : column_stack::claimInsertWeight(column, row, 1.0, stackSpace());
    column_stack::insertRow(column, row, view, {.heightWeight = insertedWeight});
  }

  bool ScrollingLayout::insertTab(View* view, int columnIndex, int rowIndex, const View* member) {
    if (view == nullptr || columnOf(view) >= 0 || !contains(columnIndex)) {
      return false;
    }
    Column& column = at(columnIndex);
    const TabGroup* group = tabGroupOf(column, member);
    if (group == nullptr || rowIndex < 0) {
      return false;
    }
    const auto row = static_cast<size_t>(rowIndex);
    if (row < group->first || row > group->end()) {
      return false;
    }
    column_stack::insertRow(column, row, view, {}, column.tabs.groupIndexAt(group->first));
    return true;
  }

  bool ScrollingLayout::consume(View* view, int direction) {
    const int sourceColumn = columnOf(view);
    const int destinationColumn = sourceColumn + direction;
    if ((direction != -1 && direction != 1) || sourceColumn < 0 || !contains(destinationColumn)) {
      return false;
    }
    Column& source = at(sourceColumn);
    Column& destination = at(destinationColumn);
    // Remember width for later expel
    const double rememberedExtent = column_stack::normalExtent(source);
    const int row = rowOf(view);
    if (row < 0) {
      return false;
    }
    const column_stack::RowExtent erased = column_stack::eraseRow(source, static_cast<size_t>(row));
    // Joining a tab group adds no unit, so only a row of its own claims the column's free space. Its old weight was a
    // share of another column, so it joins as a new window does.
    const column_stack::JoinPoint join = column_stack::joinPoint(destination, m_config->tabs.newTabPosition);
    const double insertedWeight =
        join.group ? erased.heightWeight : column_stack::claimInsertWeight(destination, join.row, 1.0, stackSpace());
    column_stack::insertRow(
        destination, join.row, view, {.heightWeight = insertedWeight, .rememberedExtent = rememberedExtent}, join.group
    );
    if (source.views.empty()) {
      m_columns.erase(m_columns.begin() + sourceColumn);
    }
    return true;
  }

  bool ScrollingLayout::consumeFrom(View* view, int direction) {
    int destinationColumn = columnOf(view);
    const int sourceColumn = destinationColumn + direction;
    if ((direction != -1 && direction != 1) || destinationColumn < 0 || !contains(sourceColumn)) {
      return false;
    }
    Column& source = at(sourceColumn);
    View* pulled = columnEntry(source);
    const int row = pulled != nullptr ? rowOf(pulled) : -1;
    if (row < 0) {
      return false;
    }
    // The row keeps the extent it was pulled from, so a later expel restores the column it came out of.
    const double rememberedExtent = column_stack::normalExtent(source);
    const column_stack::RowExtent erased = column_stack::eraseRow(source, static_cast<size_t>(row));
    if (source.views.empty()) {
      m_columns.erase(m_columns.begin() + sourceColumn);
      if (sourceColumn < destinationColumn) {
        --destinationColumn;
      }
    }
    Column& destination = at(destinationColumn);
    // The focused row's place in the stack is the anchor: a tab takes the pulled window beside it as another tab, and
    // any other row takes it as the row directly below. Focus stays where it was either way.
    const int focusRow = rowOf(view);
    if (const std::optional<size_t> group = destination.tabs.groupIndexAt(static_cast<size_t>(focusRow))) {
      const size_t landing = column_stack::newTabRow(destination.tabs.groups()[*group], m_config->tabs.newTabPosition);
      column_stack::insertRow(
          destination, landing, pulled, {.heightWeight = erased.heightWeight, .rememberedExtent = rememberedExtent},
          group
      );
      return true;
    }
    const auto landing = static_cast<size_t>(focusRow + 1);
    const double insertedWeight = column_stack::claimInsertWeight(destination, landing, 1.0, stackSpace());
    column_stack::insertRow(
        destination, landing, pulled, {.heightWeight = insertedWeight, .rememberedExtent = rememberedExtent}
    );
    return true;
  }

  bool ScrollingLayout::expel(View* view, int direction) {
    const int sourceColumn = columnOf(view);
    if ((direction != -1 && direction != 1) || sourceColumn < 0) {
      return false;
    }
    Column& source = at(sourceColumn);
    if (source.views.size() <= 1) {
      return false;
    }
    const int row = rowOf(view);
    if (row < 0) {
      return false;
    }
    const double sourceExtent = column_stack::normalExtent(source);
    const column_stack::RowExtent erased = column_stack::eraseRow(source, static_cast<size_t>(row));
    // A row consumed from its own column expels back to the extent it had there. A row without a remembered extent
    // keeps the width of the column it splits from.
    const double extent = erased.rememberedExtent > 0.0 ? erased.rememberedExtent : sourceExtent;
    const int destinationColumn = sourceColumn + (direction > 0 ? 1 : 0);
    m_columns.insert(m_columns.begin() + destinationColumn, column_stack::single(view, extent, opensTabbed()));
    return true;
  }

  bool ScrollingLayout::moveViewVertical(View* view, int direction) {
    const int column = columnOf(view);
    if (column < 0 || (direction != -1 && direction != 1)) {
      return false;
    }
    return column_stack::moveRow(at(column), static_cast<size_t>(rowOf(view)), direction, stackSpace());
  }

  bool ScrollingLayout::moveTab(const View* view, int direction) {
    const int column = columnOf(view);
    if (column < 0 || (direction != -1 && direction != 1)) {
      return false;
    }
    Column& col = at(column);
    const auto row = static_cast<size_t>(rowOf(view));
    const TabGroup* group = col.tabs.groupAt(row);
    if (group == nullptr || (direction < 0 && row == group->first) || (direction > 0 && row + 1 >= group->end())) {
      return false;
    }
    column_stack::swapRows(col, row, direction > 0 ? row + 1 : row - 1);
    return true;
  }

  bool ScrollingLayout::swapViews(View* a, View* b) {
    if (a == b) {
      return false;
    }
    const int firstColumn = columnOf(a);
    const int firstRow = rowOf(a);
    const int secondColumn = columnOf(b);
    const int secondRow = rowOf(b);
    if (firstColumn < 0 || firstRow < 0 || secondColumn < 0 || secondRow < 0) {
      return false;
    }
    if (firstColumn == secondColumn) {
      // Within one tab group the shown tab keeps following its view, as a row move does.
      at(firstColumn).tabs.rowsSwapped(static_cast<size_t>(firstRow), static_cast<size_t>(secondRow));
    }
    std::swap(
        at(firstColumn).views[static_cast<size_t>(firstRow)], at(secondColumn).views[static_cast<size_t>(secondRow)]
    );
    std::swap(
        at(firstColumn).rememberedScrollingExtents[static_cast<size_t>(firstRow)],
        at(secondColumn).rememberedScrollingExtents[static_cast<size_t>(secondRow)]
    );
    swapTargetViews(m_targets, a, b);
    return true;
  }

  void ScrollingLayout::removeView(View* view) {
    const int columnIndex = columnOf(view);
    if (columnIndex < 0) {
      return;
    }
    Column& column = at(columnIndex);
    column_stack::eraseRow(column, static_cast<size_t>(rowOf(view)));
    if (column.views.empty()) {
      m_columns.erase(m_columns.begin() + columnIndex);
      m_scroll.columnRemoved(columnIndex);
    } else {
      m_scroll.rowRemoved(columnIndex);
    }
    std::erase_if(m_targets, [view](const LayoutTarget& target) { return target.view == view; });
  }

  void ScrollingLayout::moveColumn(int from, int to) {
    if (!contains(from)) {
      return;
    }
    const int destination = std::clamp(to, 0, static_cast<int>(m_columns.size()) - 1);
    if (from == destination) {
      return;
    }
    Column column = std::move(at(from));
    m_columns.erase(m_columns.begin() + from);
    m_columns.insert(m_columns.begin() + destination, std::move(column));
  }

  double ScrollingLayout::scrollShiftForColumnRemoval(int columnIndex, int viewportPrimary) const {
    // A stack losing one row leaves the horizontal geometry alone; only the
    // last view out takes the column, and the space, with it.
    if (!contains(columnIndex) || viewportPrimary <= 0 || at(columnIndex).views.size() != 1) {
      return 0.0;
    }
    return m_scroll.hiddenLaneExtent(strip(viewportPrimary), columnIndex);
  }

  // The strip's centering margin disappears as soon as the column fills it (see fullscreenRestoresACenteredColumn).
  void ScrollingLayout::rememberStripRest(int columnIndex, int viewportPrimary) {
    const StripGeometry geometry = strip(viewportPrimary);
    // A background maximize can already fill the viewport without a saved position
    // (see fullscreenSkipsAnAlreadyMaximizedStripPosition).
    if (!contains(columnIndex)
        || at(columnIndex).restBeforeFill
        || geometry.fills(columnIndex, geometry.width(columnIndex))) {
      return;
    }
    at(columnIndex).restBeforeFill = m_scroll.restAround(geometry, columnIndex);
  }

  void ScrollingLayout::snapAcrossViewportFill(int columnIndex, int viewportPrimary) {
    if (!contains(columnIndex)) {
      return;
    }
    const StripGeometry geometry = strip(viewportPrimary);
    std::optional<Column::StripRest>& saved = at(columnIndex).restBeforeFill;
    if (!saved || geometry.fills(columnIndex, geometry.width(columnIndex))) {
      m_scroll.snapVisible(geometry, columnIndex);
      return;
    }
    m_scroll.returnToRest(geometry, columnIndex, *std::exchange(saved, std::nullopt));
  }

  void ScrollingLayout::arrange(const wlr_box& usable) {
    m_targets.clear();
    // Include outer border in the usable-area inset so decorations stay clear of
    // layer-shell exclusive zones (panels).
    const bool v = vertical();
    const int edgePad = m_config->edgePad;
    const int viewportPrimary = std::max(1, (v ? usable.height : usable.width) - 2 * edgePad);
    m_lastViewportPrimary = viewportPrimary;
    m_lastAvailableCross = std::max(1, (v ? usable.width : usable.height) - 2 * edgePad);
    const StripGeometry geometry = strip(viewportPrimary);
    m_scroll.limitOverscroll(geometry);

    // x() re-sums every prior column each call; keep a running position instead of calling it per column.
    int laneStart = (v ? usable.y : usable.x) + edgePad + geometry.alignOffset() - m_scroll.presentationBase();
    for (int index = 0; index < geometry.count(); ++index) {
      Column& column = at(index);
      const StripGeometry::Bleed bleed = geometry.bleed(index);
      const int width = geometry.width(index);
      if (column.restBeforeFill && !geometry.fills(index, width)) {
        column.restBeforeFill.reset();
      }
      laneStart += bleed.before;
      if (!column.views.empty()) {
        arrangeColumn(column, laneStart, width, usable);
      }
      laneStart += width + m_config->totalGap + bleed.after;
    }
  }

  void ScrollingLayout::arrangeColumn(Column& column, int primary, int width, const wlr_box& usable) {
    column_stack::ensureWeightCount(column);
    const bool v = vertical();
    // Rows stack as units: a window standing alone, or a tab group whose tabs all take the group's one share.
    const int rowCount = static_cast<int>(column.tabs.unitCount(column.views.size()));
    const int gap = m_config->totalGap;
    const int gapsTotal = std::max(0, rowCount - 1) * gap;
    const int stackCross = std::max(rowCount, m_lastAvailableCross - gapsTotal);
    const std::vector<int> extents = column_stack::extents(column, stackCross, *this, v);

    const int stackStart = (v ? usable.x : usable.y) + m_config->edgePad;
    int cross = stackStart + extents.front();
    auto extent = extents.begin() + 1;
    for (size_t start = 0; start < column.views.size(); start = column.tabs.unitEnd(start)) {
      // The last unit takes what the units above it left, so space a capped window cannot use is not lost.
      int crossSize = column.tabs.unitEnd(start) < column.views.size()
          ? *extent++
          : std::max(1, stackStart + gapsTotal + stackCross - extents.back() - cross);
      if (const TabGroup* group = column.tabs.groupAt(start)) {
        // A group holds its minimum, bar included, as a window holds its own, even when the column overflows.
        crossSize = std::max(crossSize, column_stack::unitMinCross(column, start, *this, v));
        const wlr_box unit = v ? wlr_box{.x = cross, .y = primary, .width = crossSize, .height = width}
                               : wlr_box{.x = primary, .y = cross, .width = width, .height = crossSize};
        pushTabTargets(column, *group, unit);
      } else {
        View* view = column.views[start];
        if (view != nullptr) {
          const LayoutConstraints constraints = constraintsFor(view);
          crossSize = v ? constraints.clampWidth(crossSize) : constraints.clampHeight(crossSize);
        }
        if (v) {
          m_targets.push_back({.view = view, .x = cross, .y = primary, .width = crossSize, .height = width});
        } else {
          m_targets.push_back({.view = view, .x = primary, .y = cross, .width = width, .height = crossSize});
        }
      }
      cross += crossSize + gap;
    }
  }

  void ScrollingLayout::pushTabTargets(const Column& column, const TabGroup& group, const wlr_box& unit) {
    // Every tab gets the group's unit less its bar.
    const bool v = vertical();
    const wlr_box shared = tabbedBox(unit, group.count, group.bar);
    for (size_t row = group.first; row < group.end() && row < column.views.size(); ++row) {
      View* view = column.views[row];
      const LayoutConstraints constraints = constraintsFor(view);
      // The primary extent comes from the lane, already clamped for every member; only the cross extent is the view's.
      const int width = v ? constraints.clampWidth(shared.width) : shared.width;
      const int height = v ? shared.height : constraints.clampHeight(shared.height);
      m_targets.push_back({.view = view, .x = shared.x, .y = shared.y, .width = width, .height = height});
    }
  }

  bool ScrollingLayout::setTabbed(const View* view, bool tabbed) {
    const int columnIndex = columnOf(view);
    if (columnIndex < 0) {
      return false;
    }
    const auto row = static_cast<size_t>(rowOf(view));
    return tabbed ? column_stack::groupRows(at(columnIndex), row) : column_stack::ungroupRows(at(columnIndex), row);
  }

  bool ScrollingLayout::setTabBar(const View* view, std::optional<bool> shown) {
    const int columnIndex = columnOf(view);
    if (columnIndex < 0) {
      return false;
    }
    Column& column = at(columnIndex);
    const auto row = static_cast<size_t>(rowOf(view));
    const TabGroup* group = column.tabs.groupAt(row);
    if (group == nullptr) {
      return false;
    }
    const bool current = tabBarShown(*m_config, group->count, group->bar);
    const bool target = shown.value_or(!current);
    column.tabs.setBar(row, target);
    return target != current;
  }

  bool ScrollingLayout::adoptTabs(int columnIndex, const ColumnTabs& tabs) {
    if (!contains(columnIndex)) {
      return false;
    }
    Column& column = at(columnIndex);
    if (!tabs.empty() && tabs.groups().back().end() > column.views.size()) {
      return false;
    }
    column.tabs = tabs;
    return true;
  }

  bool ScrollingLayout::selectTab(const View* view) {
    const int columnIndex = columnOf(view);
    if (columnIndex < 0) {
      return false;
    }
    return at(columnIndex).tabs.select(static_cast<size_t>(rowOf(view)));
  }

  Layout::InitialSize ScrollingLayout::initialSize(
      const wlr_box& usable, bool wantMaximized, std::optional<double> ruleExtent, std::optional<int> ruleExtentPx,
      const View* /*splitAnchor*/
  ) const {
    const wlr_box content = contentArea(usable);
    const int viewportPrimary = vertical() ? content.height : content.width;
    int extent = 0;
    if (wantMaximized) {
      extent = viewportPrimary;
    } else if (ruleExtentPx) {
      // The rule's px range is checked at parse; the wide ceiling, not the viewport, bounds it.
      extent = std::clamp(*ruleExtentPx, 1, fractionalWidth(viewportPrimary, kMaxWideFraction));
    } else if (ruleExtent) {
      extent = fractionalWidth(viewportPrimary, *ruleExtent);
    } else if (m_config->scrolling.defaultExtentFraction) {
      extent = fractionalWidth(viewportPrimary, *m_config->scrolling.defaultExtentFraction);
    }
    // A column that opens tabbed gives its bar the space its window would otherwise take, on whichever side the bar is.
    // A primary extent of 0 leaves that size to the client, and stays 0.
    const bool v = vertical();
    const wlr_box lane = v ? wlr_box{.x = 0, .y = 0, .width = content.width, .height = std::max(1, extent)}
                           : wlr_box{.x = 0, .y = 0, .width = std::max(1, extent), .height = content.height};
    const wlr_box shared = opensTabbed() ? tabbedBox(lane, 1, std::nullopt) : lane;
    if (v) {
      return {.width = shared.width, .height = extent > 0 ? shared.height : 0};
    }
    return {.width = extent > 0 ? shared.width : 0, .height = shared.height};
  }

  wlr_box ScrollingLayout::targetBox(const View* view) const { return boxOf(m_targets, view); }

  bool ScrollingLayout::cycleWidth(int columnIndex, int direction) {
    if (!contains(columnIndex)) {
      return false;
    }
    Column& column = at(columnIndex);
    column.widthFrac = nextFractionPreset(m_config->extentPresets, column.widthFrac, direction);
    clearFullWidthState(columnIndex);
    return true;
  }

  bool ScrollingLayout::toggleFullWidth(int columnIndex, std::optional<int> revealViewport) {
    if (!contains(columnIndex)) {
      return false;
    }
    Column& column = at(columnIndex);
    if (column.savedWidthFrac > 0.0) {
      column.widthFrac = column.savedWidthFrac;
      if (revealViewport) {
        column.savedWidthFrac = 0.0;
        snapAcrossViewportFill(columnIndex, *revealViewport);
      } else {
        clearFullWidthState(columnIndex);
      }
      return false;
    }

    column.savedWidthFrac = column.widthFrac;
    column.widthFrac = 1.0;
    if (revealViewport) {
      // A client limit can keep a maximized column narrower than the viewport.
      if (columnWidth(columnIndex, *revealViewport) < *revealViewport) {
        column.restBeforeFill.reset();
      }
      snapVisible(columnIndex, *revealViewport);
    }
    return true;
  }

  bool ScrollingLayout::setWidthFraction(int columnIndex, double fraction) {
    if (!contains(columnIndex)) {
      return false;
    }
    Column& column = at(columnIndex);
    column.widthFrac = std::clamp(fraction, 0.1, kMaxWideFraction);
    clearFullWidthState(columnIndex);
    return true;
  }

  void ScrollingLayout::clearFullWidthState(int columnIndex) {
    if (!widthMaximized(columnIndex)) {
      return;
    }
    Column& column = at(columnIndex);
    column.savedWidthFrac = 0.0;
    // Another request can precede arrange (see backgroundUnmaximizeKeepsTheRestOnlyWhileFullscreen).
    if (column.restBeforeFill && !viewportCover(column, *this)) {
      column.restBeforeFill.reset();
    }
  }

  double ScrollingLayout::widthFraction(int columnIndex) const {
    if (!contains(columnIndex)) {
      return m_config->scrolling.defaultExtentFraction.value_or(0.5);
    }
    return at(columnIndex).widthFrac;
  }

  double ScrollingLayout::heightFraction(const View* view) const {
    const int columnIndex = columnOf(view);
    if (columnIndex < 0) {
      return 1.0;
    }
    const Column& column = at(columnIndex);
    const int row = rowOf(view);
    // A lone row is not automatically full height: the edge gaps it can be dragged away from count towards the
    // column's weight, so the same weight-over-total ratio describes solo and stacked rows alike.
    return std::max(column_stack::kMinHeightWeight, heightWeight(columnIndex, row)) / column_stack::totalWeight(column);
  }

  bool ScrollingLayout::setHeightFraction(View* view, double fraction) {
    const int columnIndex = columnOf(view);
    if (columnIndex < 0) {
      return false;
    }
    const auto row = static_cast<size_t>(rowOf(view));
    column_stack::setUnitFraction(at(columnIndex), row, fraction, *this, stackSpace());
    return true;
  }

  bool ScrollingLayout::setRowBoundary(int columnIndex, int upperRow, double upperWeight, double lowerWeight) {
    if (!contains(columnIndex)) {
      return false;
    }
    Column& column = at(columnIndex);
    column_stack::ensureWeightCount(column);
    // The boundary below the unit holding `upperRow`, which the next unit shares.
    const size_t lowerRow = upperRow < 0 ? column.views.size() : column.tabs.unitEnd(static_cast<size_t>(upperRow));
    if (lowerRow >= column.views.size()) {
      return false;
    }
    column_stack::setUnitWeight(
        column, static_cast<size_t>(upperRow), std::max(column_stack::kMinHeightWeight, upperWeight)
    );
    column_stack::setUnitWeight(column, lowerRow, std::max(column_stack::kMinHeightWeight, lowerWeight));
    return true;
  }

  bool ScrollingLayout::setHeightWeight(int columnIndex, int row, double weight) {
    if (!contains(columnIndex)) {
      return false;
    }
    Column& column = at(columnIndex);
    column_stack::ensureWeightCount(column);
    if (row < 0 || row >= static_cast<int>(column.heightWeights.size())) {
      return false;
    }
    column_stack::setUnitWeight(column, static_cast<size_t>(row), std::max(column_stack::kMinHeightWeight, weight));
    return true;
  }

  bool ScrollingLayout::setTopGapWeight(int columnIndex, double weight) {
    if (!contains(columnIndex)) {
      return false;
    }
    at(columnIndex).topGapWeight = std::max(0.0, weight);
    return true;
  }

  bool ScrollingLayout::setBottomGapWeight(int columnIndex, double weight) {
    if (!contains(columnIndex)) {
      return false;
    }
    at(columnIndex).bottomGapWeight = std::max(0.0, weight);
    return true;
  }

  double ScrollingLayout::heightWeight(int columnIndex, int row) const {
    if (!contains(columnIndex)) {
      return 1.0;
    }
    const Column& column = at(columnIndex);
    if (row < 0 || row >= static_cast<int>(column.heightWeights.size())) {
      return 1.0;
    }
    return column.heightWeights[static_cast<size_t>(row)];
  }

  double ScrollingLayout::topGapWeight(int columnIndex) const {
    if (!contains(columnIndex)) {
      return 0.0;
    }
    return at(columnIndex).topGapWeight;
  }

  double ScrollingLayout::bottomGapWeight(int columnIndex) const {
    if (!contains(columnIndex)) {
      return 0.0;
    }
    return at(columnIndex).bottomGapWeight;
  }

  uint32_t ScrollingLayout::resizeEdgesAt(const View* view, double cx, double cy) const {
    wlr_box box = targetBox(view);
    if (box.width <= 0 || box.height <= 0) {
      return WLR_EDGE_RIGHT;
    }
    const int offset = static_cast<int>(std::lround(scrollPresentationOffset()));
    (vertical() ? box.y : box.x) += offset;
    return sanitizeResizeEdges(view, resizeEdgesForPoint(box, cx, cy));
  }

  uint32_t ScrollingLayout::sanitizeResizeEdges(const View* view, uint32_t edges) const {
    const int columnIndex = columnOf(view);
    const AxisAlign align = resolveAxisAlign(m_config->scrolling.underfullStrip, vertical());
    const StripEdges axes = stripEdges(vertical());
    // A start-aligned strip begins at the viewport edge, so its first column can only grow away from it.
    if (columnIndex == 0 && align == AxisAlign::Start) {
      edges &= ~axes.primaryStart;
    }
    // An end-aligned underfull strip rests against the far viewport edge, so its last column's outer edge is pinned.
    if ((edges & axes.primaryEnd) != 0
        && columnIndex >= 0
        && columnIndex == static_cast<int>(m_columns.size()) - 1
        && align == AxisAlign::End
        && isUnderfull(m_lastViewportPrimary)) {
      edges &= ~axes.primaryEnd;
    }
    return edges;
  }

  std::unique_ptr<ResizeGrab> ScrollingLayout::beginResize(View* view, uint32_t edges, const wlr_box& usable) {
    return beginScrollingResize(*this, view, edges, usable);
  }

  std::unique_ptr<ResizeGrab>
  ScrollingLayout::beginSplitResize(View* view, uint32_t preferred, uint32_t opposite, const wlr_box& usable) {
    return beginScrollingSplitResize(*this, view, preferred, opposite, usable);
  }

} // namespace umbriel
