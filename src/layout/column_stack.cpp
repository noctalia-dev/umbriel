#include "layout/column_stack.h"

#include "config/layout.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <span>
#include <utility>

namespace umbriel::column_stack {

  namespace {

    void ensureRememberedExtentCount(Column& column) {
      while (column.rememberedScrollingExtents.size() < column.views.size()) {
        column.rememberedScrollingExtents.push_back(0.0);
      }
      if (column.rememberedScrollingExtents.size() > column.views.size()) {
        column.rememberedScrollingExtents.resize(column.views.size());
      }
    }

    // Takes up to `needed` from `amounts`, each in proportion to its room above its floor, and returns what it took.
    double takeAboveFloors(std::span<double> amounts, std::span<const double> floors, double needed) {
      double room = 0.0;
      for (size_t i = 0; i < amounts.size(); ++i) {
        room += std::max(0.0, amounts[i] - floors[i]);
      }
      const double taken = std::min(needed, room);
      if (taken <= 0.0) {
        return 0.0;
      }
      for (size_t i = 0; i < amounts.size(); ++i) {
        amounts[i] -= std::max(0.0, amounts[i] - floors[i]) * (taken / room);
      }
      return taken;
    }

    // Rotate rows [first, last) of every per-row vector so row `middle` comes first. Tab groups are the caller's to
    // follow.
    void rotateRows(Column& column, size_t first, size_t middle, size_t last) {
      ensureWeightCount(column);
      ensureRememberedExtentCount(column);
      const auto rotate = [&](auto& rows) {
        std::rotate(
            rows.begin() + static_cast<std::ptrdiff_t>(first), rows.begin() + static_cast<std::ptrdiff_t>(middle),
            rows.begin() + static_cast<std::ptrdiff_t>(last)
        );
      };
      rotate(column.views);
      rotate(column.heightWeights);
      rotate(column.rememberedScrollingExtents);
    }

  } // namespace

  double normalExtent(const Column& column) {
    return column.savedWidthFrac > 0.0 ? column.savedWidthFrac : column.widthFrac;
  }

  void ensureWeightCount(Column& column) {
    while (column.heightWeights.size() < column.views.size()) {
      column.heightWeights.push_back(1.0);
    }
    if (column.heightWeights.size() > column.views.size()) {
      column.heightWeights.resize(column.views.size());
    }
  }

  Column single(View* view, double widthFraction, bool tabbed) {
    Column column;
    column.widthFrac = widthFraction;
    insertRow(column, 0, view, {});
    if (tabbed) {
      column.tabs.form(0, 1, 0);
    }
    return column;
  }

  void insertRow(Column& column, size_t at, View* view, RowExtent row, std::optional<size_t> into) {
    ensureWeightCount(column);
    ensureRememberedExtentCount(column);
    // A row alone in its column remembers the column's extent from before another row joins it.
    if (column.views.size() == 1) {
      column.rememberedScrollingExtents.front() = normalExtent(column);
    }
    at = std::min(at, column.views.size());
    const auto offset = static_cast<std::ptrdiff_t>(at);
    column.views.insert(column.views.begin() + offset, view);
    column.heightWeights.insert(column.heightWeights.begin() + offset, row.heightWeight);
    column.rememberedScrollingExtents.insert(column.rememberedScrollingExtents.begin() + offset, row.rememberedExtent);
    column.tabs.rowInserted(at, into);
    if (const TabGroup* group = column.tabs.groupAt(at); group != nullptr && group->count > 1) {
      column.heightWeights[at] = column.heightWeights[at == group->first ? at + 1 : group->first];
    }
  }

  RowExtent eraseRow(Column& column, size_t row) {
    ensureWeightCount(column);
    ensureRememberedExtentCount(column);
    const auto at = static_cast<std::ptrdiff_t>(row);
    const RowExtent erased{
        .heightWeight = column.heightWeights[row],
        .rememberedExtent = column.rememberedScrollingExtents[row],
    };
    column.views.erase(column.views.begin() + at);
    column.heightWeights.erase(column.heightWeights.begin() + at);
    column.rememberedScrollingExtents.erase(column.rememberedScrollingExtents.begin() + at);
    column.tabs.rowErased(row);
    // A unit left alone forgets its share of the old stack, so the next window to join splits the column evenly. Its
    // edge gaps scale with it to keep the look unchanged.
    if (!column.views.empty() && column.tabs.unitCount(column.views.size()) == 1) {
      const double weight = std::max(kMinHeightWeight, column.heightWeights.front());
      column.topGapWeight /= weight;
      column.bottomGapWeight /= weight;
      std::ranges::fill(column.heightWeights, 1.0);
    }
    return erased;
  }

  void swapRows(Column& column, size_t first, size_t second) {
    ensureWeightCount(column);
    ensureRememberedExtentCount(column);
    std::swap(column.views[first], column.views[second]);
    std::swap(column.heightWeights[first], column.heightWeights[second]);
    std::swap(column.rememberedScrollingExtents[first], column.rememberedScrollingExtents[second]);
    column.tabs.rowsSwapped(first, second);
  }

  bool moveRow(Column& column, size_t row, int direction, const Space& space) {
    const size_t start = column.tabs.unitStart(row);
    const size_t end = column.tabs.unitEnd(row);
    // A tab steps out of its group toward the move, keeping the group's extent as its own. Out of the column's end it
    // lands in that end's free space instead, as a row added there would.
    if (end - start > 1) {
      const size_t edge = direction > 0 ? end - 1 : start;
      const double weight = claimInsertWeight(column, direction > 0 ? end : start, column.heightWeights[start], space);
      // The group shows the tab before it, or after it when it was first, as when it closes.
      const View* shown = column.views[row > start ? row - 1 : row + 1];
      if (direction > 0) {
        rotateRows(column, row, row + 1, end);
      } else {
        rotateRows(column, start, row, row + 1);
      }
      column.tabs.leave(edge);
      column.tabs.select(static_cast<size_t>(std::ranges::find(column.views, shown) - column.views.begin()));
      column.heightWeights[edge] = weight;
      return true;
    }
    const bool down = direction > 0;
    if ((down && end >= column.views.size()) || (!down && start == 0)) {
      return false;
    }
    const size_t neighbor = down ? end : start - 1;
    // A window standing alone steps into a tab group it meets, as its nearest tab, and shows there.
    if (!column.tabs.groupAt(row)) {
      if (const std::optional<size_t> group = column.tabs.groupIndexAt(neighbor)) {
        column.tabs.join(row, *group);
        column.tabs.select(row);
        setUnitWeight(column, row, column.heightWeights[neighbor]);
        return true;
      }
    }
    // Otherwise the two units trade places, each keeping its extent.
    const size_t first = down ? start : column.tabs.unitStart(neighbor);
    const size_t middle = down ? end : start;
    const size_t last = down ? column.tabs.unitEnd(neighbor) : end;
    rotateRows(column, first, middle, last);
    column.tabs.unitsSwapped(first, middle, last);
    return true;
  }

  JoinPoint joinPoint(const Column& column, NewTabPosition position) {
    const std::optional<size_t> last =
        column.views.empty() ? std::nullopt : column.tabs.groupIndexAt(column.views.size() - 1);
    if (!last) {
      return {.row = column.views.size(), .group = std::nullopt};
    }
    return {.row = newTabRow(column.tabs.groups()[*last], position), .group = last};
  }

  size_t newTabRow(const TabGroup& group, NewTabPosition position) {
    return position == NewTabPosition::AfterActive ? group.active + 1 : group.end();
  }

  double claimInsertWeight(Column& column, size_t row, double fallbackWeight, const Space& space) {
    ensureWeightCount(column);
    // Units, not rows: the stack gains one unit, and a tab group is one.
    const int existingRows = static_cast<int>(column.tabs.unitCount(column.views.size()));
    double edgeGapWeight = 0.0;
    bool consumesTopGap = false;
    bool consumesBottomGap = false;
    if (row == 0 && column.topGapWeight > 0.0) {
      edgeGapWeight = column.topGapWeight;
      consumesTopGap = true;
    } else if (row == column.views.size() && column.bottomGapWeight > 0.0) {
      edgeGapWeight = column.bottomGapWeight;
      consumesBottomGap = true;
    }
    if (edgeGapWeight <= 0.0) {
      return fallbackWeight;
    }

    double insertedWeight = edgeGapWeight;
    if (space.cross > 0) {
      const int oldStackHeight = std::max(existingRows, space.cross - std::max(0, existingRows - 1) * space.gap);
      const int newStackHeight = std::max(existingRows + 1, space.cross - existingRows * space.gap);
      const double oldTotalWeight = totalWeight(column);
      const double unchangedWeight = oldTotalWeight - edgeGapWeight;
      const double newTotalWeight =
          oldTotalWeight * static_cast<double>(newStackHeight) / static_cast<double>(oldStackHeight);
      insertedWeight = std::max(kMinHeightWeight, newTotalWeight - unchangedWeight);
    }
    if (consumesTopGap) {
      column.topGapWeight = 0.0;
    }
    if (consumesBottomGap) {
      column.bottomGapWeight = 0.0;
    }
    return insertedWeight;
  }

  bool groupRows(Column& column, size_t row) {
    ensureWeightCount(column);
    if (column.tabs.groupAt(row) != nullptr) {
      return false;
    }
    // The run of rows standing alone around `row`, as far as the nearest tab groups, becomes one group showing it. The
    // group counts as one row of the run's average extent; alone in its column, it keeps the space the run had.
    size_t first = row;
    while (first > 0 && column.tabs.groupAt(first - 1) == nullptr) {
      --first;
    }
    size_t end = row + 1;
    while (end < column.views.size() && column.tabs.groupAt(end) == nullptr) {
      ++end;
    }
    double extent = 0.0;
    for (size_t member = first; member < end; ++member) {
      extent += std::max(kMinHeightWeight, column.heightWeights[member]);
    }
    const auto count = static_cast<double>(end - first);
    column.tabs.form(first, end - first, row);
    if (column.tabs.unitCount(column.views.size()) == 1) {
      column.topGapWeight /= count;
      column.bottomGapWeight /= count;
    }
    setUnitWeight(column, row, extent / count);
    return true;
  }

  bool ungroupRows(Column& column, size_t row) {
    const TabGroup* group = column.tabs.groupAt(row);
    if (group == nullptr) {
      return false;
    }
    // Each tab becomes a row as tall as the group. Alone in its column, the tabs share the group's space and the
    // column's free space stays.
    if (column.tabs.unitCount(column.views.size()) == 1) {
      column.topGapWeight *= static_cast<double>(group->count);
      column.bottomGapWeight *= static_cast<double>(group->count);
    }
    column.tabs.dissolve(row);
    return true;
  }

  double totalWeight(const Column& column) {
    double sum = std::max(0.0, column.topGapWeight) + std::max(0.0, column.bottomGapWeight);
    for (size_t row = 0; row < column.heightWeights.size(); row = column.tabs.unitEnd(row)) {
      sum += std::max(kMinHeightWeight, column.heightWeights[row]);
    }
    return std::max(kMinHeightWeight, sum);
  }

  void setUnitWeight(Column& column, size_t row, double weight) {
    ensureWeightCount(column);
    const size_t end = std::min(column.tabs.unitEnd(row), column.heightWeights.size());
    for (size_t member = column.tabs.unitStart(row); member < end; ++member) {
      column.heightWeights[member] = weight;
    }
  }

  void setUnitFraction(Column& column, size_t row, double fraction, const Layout& layout, const Space& space) {
    ensureWeightCount(column);
    const double total = totalWeight(column);
    const int unitCount = static_cast<int>(column.tabs.unitCount(column.views.size()));
    // A tab sizes its whole group, the unit it shows in.
    if (unitCount == 1) {
      // No sibling row to trade weight with, so the remainder goes to the column's edge gaps, exactly as dragging the
      // window's top or bottom edge does. An ungapped window keeps its top edge and frees the space below, which is
      // where the next window in the column lands. Existing gaps keep their proportion, so a window a drag pushed
      // against one end stays there.
      const double target = std::clamp(fraction, 0.1, 1.0);
      const double remainder = total * (1.0 - target);
      const double topGap = std::max(0.0, column.topGapWeight);
      const double gaps = topGap + std::max(0.0, column.bottomGapWeight);
      const double topShare = gaps > 0.0 ? topGap / gaps : 0.0;
      column.topGapWeight = remainder * topShare;
      column.bottomGapWeight = remainder - column.topGapWeight;
      setUnitWeight(column, row, std::max(kMinHeightWeight, total * target));
      return;
    }
    const bool vertical = layout.layoutConfig()->scrolling.direction == ScrollingDirection::Vertical;
    // The column's total weight stays the same, so the units it does not resize keep their scale. Each unit has a
    // floor, the weight below which it would show less than its minimum, and none is taken past it.
    const int stack = std::max(unitCount, space.cross - (unitCount - 1) * space.gap);
    const size_t own = column.tabs.unitStart(row);
    std::vector<size_t> starts;
    std::vector<double> weights;
    std::vector<double> floors;
    size_t resized = 0;
    for (size_t start = 0; start < column.views.size(); start = column.tabs.unitEnd(start)) {
      resized = start == own ? starts.size() : resized;
      starts.push_back(start);
      weights.push_back(std::max(kMinHeightWeight, column.heightWeights[start]));
      const auto minimum = space.cross > 0 ? unitMinCross(column, start, layout, vertical) : 0;
      floors.push_back(std::max(kMinHeightWeight, static_cast<double>(minimum) / stack * total));
    }
    const double othersFloor = std::accumulate(floors.begin(), floors.end(), 0.0) - floors[resized];
    const double target = std::clamp(fraction * total, floors[resized], std::max(floors[resized], total - othersFloor));
    double change = target - weights[resized];
    // The resized unit gives none of its own growth.
    floors[resized] = weights[resized];

    // Free space in the column takes the change first, as it does for a lone row, so the other units keep their size.
    // Growing past it takes from the units with room above their floors; shrinking a column without free space gives to
    // the other units in proportion.
    std::array<double, 2> gaps{std::max(0.0, column.topGapWeight), std::max(0.0, column.bottomGapWeight)};
    const double freeSpace = gaps[0] + gaps[1];
    if (change > 0.0) {
      change -= takeAboveFloors(gaps, std::array<double, 2>{}, change);
      takeAboveFloors(weights, floors, change);
    } else if (freeSpace > 0.0) {
      for (double& gap : gaps) {
        gap -= change * gap / freeSpace;
      }
    } else {
      const double others = total - weights[resized];
      for (double& weight : weights) {
        weight -= change * weight / others;
      }
    }
    weights[resized] = target;
    column.topGapWeight = gaps[0];
    column.bottomGapWeight = gaps[1];
    for (size_t unit = 0; unit < starts.size(); ++unit) {
      setUnitWeight(column, starts[unit], weights[unit]);
    }
  }

  int unitMinCross(const Column& column, size_t row, const Layout& layout, bool vertical) {
    int minimum = 0;
    const size_t end = std::min(column.tabs.unitEnd(row), column.views.size());
    for (size_t member = column.tabs.unitStart(row); member < end; ++member) {
      if (const View* view = column.views[member]) {
        const LayoutConstraints constraints = layout.constraintsFor(view);
        minimum = std::max(minimum, vertical ? constraints.minWidth : constraints.minHeight);
      }
    }
    const TabGroup* group = column.tabs.groupAt(row);
    if (group != nullptr && tabBarAcross(layout.layoutConfig()->tabs.barPosition) != vertical) {
      minimum += layout.tabBarReserve(group->count, group->bar);
    }
    return minimum;
  }

  std::vector<int> extents(const Column& column, int stack, const Layout& layout, bool vertical) {
    const double scale = static_cast<double>(stack) / totalWeight(column);
    std::array<double, 2> gaps{
        std::max(0.0, column.topGapWeight) * scale, std::max(0.0, column.bottomGapWeight) * scale
    };
    std::vector<double> units;
    std::vector<double> minimums;
    double missing = 0.0;
    for (size_t start = 0; start < column.views.size(); start = column.tabs.unitEnd(start)) {
      const auto minimum = static_cast<double>(unitMinCross(column, start, layout, vertical));
      const double share = std::max(kMinHeightWeight, column.heightWeights[start]) * scale;
      missing += std::max(0.0, minimum - share);
      units.push_back(std::max(share, minimum));
      minimums.push_back(minimum);
    }
    missing -= takeAboveFloors(gaps, std::array<double, 2>{}, missing);
    takeAboveFloors(units, minimums, missing);

    std::vector<int> result{static_cast<int>(std::lround(gaps[0]))};
    for (size_t unit = 0; unit + 1 < units.size(); ++unit) {
      result.push_back(std::max(1, static_cast<int>(std::lround(units[unit]))));
    }
    result.push_back(static_cast<int>(std::lround(gaps[1])));
    return result;
  }

} // namespace umbriel::column_stack
