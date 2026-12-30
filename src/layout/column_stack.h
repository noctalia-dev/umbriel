#pragma once

#include "layout/layout.h"

#include <cstddef>
#include <optional>
#include <vector>

namespace umbriel {

  // The rows of one scrolling column: which views it stacks, how they share the cross axis, and which runs of them show
  // as tabs. A column's per-row vectors change together, and its tab selection follows its view through every change.
  // A tab group is one unit of the stack, so its rows share one weight, which counts once.
  namespace column_stack {

    inline constexpr double kMinHeightWeight = 0.05;

    // What the last arrange gave a column's stack; no cross extent before the first one.
    struct Space {
      int cross = 0;
      int gap = 0;
    };

    // How large a row is: its share of the stack, and the width fraction of the column it was consumed from, 0 without
    // one.
    struct RowExtent {
      double heightWeight = 1.0;
      double rememberedExtent = 0.0;
    };

    // Where a window joining a column by consume lands: among the tabs of the column's last unit when that is a tab
    // group, after its shown tab when new tabs go there, otherwise in a row of its own at the end.
    struct JoinPoint {
      size_t row = 0;
      std::optional<size_t> group;
    };

    // The width fraction the column has outside of a maximize.
    double normalExtent(const Column& column);

    // A column made for `view` alone.
    Column single(View* view, double widthFraction, bool tabbed);
    // A row joining a tab group, strictly inside one or into group `into`, takes the group's shared extent rather than
    // `row.heightWeight`.
    void insertRow(Column& column, size_t at, View* view, RowExtent row, std::optional<size_t> into = std::nullopt);
    RowExtent eraseRow(Column& column, size_t row);
    void swapRows(Column& column, size_t first, size_t second);
    // Moves the unit holding `row` past its neighbor, or a tab out of or into a group. False at the column's ends.
    bool moveRow(Column& column, size_t row, int direction, const Space& space);

    JoinPoint joinPoint(const Column& column, NewTabPosition position);
    // The row a window joining `group` as a tab takes: after its shown tab when new tabs go there, else at its end.
    size_t newTabRow(const TabGroup& group, NewTabPosition position);
    // Weight for a row about to be added at `row`, and the gap it takes over. A column keeps free space at its ends as
    // gap weight (pointer drags and secondary extent actions both put it there), and that free space is exactly where
    // the next row belongs, so the incoming row claims it instead of squeezing in beside it. Without a gap to claim the
    // row keeps `fallbackWeight`. The scaling keeps the other rows at their current pixel extents across the stack
    // shrinking by one inter-row gap.
    double claimInsertWeight(Column& column, size_t row, double fallbackWeight, const Space& space);

    // Shows the run of rows standing alone around `row` as one tab group. False when the row is in a group already.
    bool groupRows(Column& column, size_t row);
    // Stacks the tabs of the group holding `row` again. False without a group.
    bool ungroupRows(Column& column, size_t row);

    void ensureWeightCount(Column& column);
    double totalWeight(const Column& column);
    // Every row of the unit holding `row` takes `weight`: the tabs of a group share one extent.
    void setUnitWeight(Column& column, size_t row, double weight);
    // Sizes the unit holding `row` to `fraction` of the stack.
    void setUnitFraction(Column& column, size_t row, double fraction, const Layout& layout, const Space& space);
    // The heaviest minimum extent on the stacking axis among the rows of the unit holding `row`, plus a tab group's bar
    // when the bar stacks with its tabs.
    int unitMinCross(const Column& column, size_t row, const Layout& layout, bool vertical);
    // The extents of a column's start gap, each unit but the last and its end gap across `stack`. Each takes its
    // weight's share; a unit below its minimum takes the difference from the gaps first, then from the units above
    // their minimums, so the column overflows only when its minimums do not fit.
    std::vector<int> extents(const Column& column, int stack, const Layout& layout, bool vertical);

  } // namespace column_stack

} // namespace umbriel
