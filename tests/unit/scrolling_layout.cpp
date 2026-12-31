#include "check.h"
#include "config/layout.h"
#include "layout/scrolling.h"

// clang-format off
// See chord.cpp: <cmath> must precede the wayland chain.
#include <cmath>
#include <algorithm>
#include <array>
#include <optional>
#include <wlr/util/box.h>
#include <wlr/util/edges.h>
// clang-format on

using umbriel::CenterFocusedColumn;
using umbriel::Column;
using umbriel::Layout;
using umbriel::LayoutConstraints;
using umbriel::ResolvedLayoutConfig;
using umbriel::ScrollingDirection;
using umbriel::ScrollingLayout;
using umbriel::UnderfullStripAlign;
using umbriel::View;

namespace {

  // The layout treats View as an opaque identity, so tests never need a real
  // one. These are addresses, never dereferenced.
  View* stub(int id) { return reinterpret_cast<View*>(static_cast<uintptr_t>(0x1000 + (id * 0x10))); }

  LayoutConstraints fullscreenFirstView(const View* view) { return {.fullscreen = view == stub(0)}; }
  LayoutConstraints fullscreenSecondView(const View* view) { return {.fullscreen = view == stub(1)}; }

  // Mirrors the shipped defaults
  // totalGap = gap + 2 * border = 12,  edgePad = gap + border = 10
  ResolvedLayoutConfig defaultConfig() {
    ResolvedLayoutConfig config;
    config.gap = 8;
    config.totalGap = 12;
    config.edgePad = 10;
    config.scrolling.defaultExtentFraction = 0.5;
    config.scrolling.underfullStrip = UnderfullStripAlign::Center;
    config.extentPresets = {1.0 / 3, 0.5, 2.0 / 3};
    return config;
  }

  constexpr int kViewport = 1260;        // 1280 output minus 2 * edgePad
  constexpr int kVerticalViewport = 700; // 720 output minus 2 * edgePad
  constexpr wlr_box kUsable{0, 0, 1280, 720};

  // Fixture holding the config alive: Layout keeps a raw pointer to it.
  struct Fixture {
    ResolvedLayoutConfig config = defaultConfig();
    ScrollingLayout layout;

    explicit Fixture(ScrollingDirection direction = ScrollingDirection::Horizontal) {
      config.scrolling.direction = direction;
      layout.setConfig(&config);
    }

    void addColumns(int count) {
      for (int i = 0; i < count; ++i) {
        layout.insertView(stub(i), i);
      }
    }

    bool toggleMaximize(int column, int viewport) {
      if (!layout.widthMaximized(column)) {
        layout.rememberStripRest(column, viewport);
      }
      return layout.toggleFullWidth(column, viewport);
    }

    void enterViewportFill(int column, int viewport, umbriel::LayoutConstraintsFn constraints) {
      layout.rememberStripRest(column, viewport);
      layout.setConstraints(constraints);
      layout.snapAcrossViewportFill(column, viewport);
    }

    void leaveViewportFill(int column, int viewport, umbriel::LayoutConstraintsFn constraints = nullptr) {
      layout.setConstraints(constraints);
      layout.snapAcrossViewportFill(column, viewport);
    }
  };

} // namespace

// column bookkeeping
UMBRIEL_TEST(insertAndRemoveTracksColumns) {
  Fixture fixture;
  fixture.addColumns(3);
  CHECK_EQ(fixture.layout.columns().size(), size_t{3});
  CHECK_EQ(fixture.layout.columnOf(stub(0)), 0);
  CHECK_EQ(fixture.layout.columnOf(stub(2)), 2);
  CHECK_EQ(fixture.layout.rowOf(stub(1)), 0);

  fixture.layout.removeView(stub(1));
  CHECK_EQ(fixture.layout.columns().size(), size_t{2});
  CHECK_EQ(fixture.layout.columnOf(stub(1)), -1);
  CHECK_EQ(fixture.layout.columnOf(stub(2)), 1);
}

UMBRIEL_TEST(insertIsIdempotentPerView) {
  Fixture fixture;
  fixture.layout.insertView(stub(0), 0);
  fixture.layout.insertView(stub(0), 0);
  CHECK_EQ(fixture.layout.columns().size(), size_t{1});
}

UMBRIEL_TEST(unknownViewHasNoColumnOrRow) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK_EQ(fixture.layout.columnOf(stub(99)), -1);
  CHECK_EQ(fixture.layout.rowOf(stub(99)), -1);
  CHECK_EQ(fixture.layout.columnOf(nullptr), -1);
}

UMBRIEL_TEST(moveColumnReorders) {
  Fixture fixture;
  fixture.addColumns(3);
  fixture.layout.moveColumn(0, 2);
  CHECK_EQ(fixture.layout.columnOf(stub(0)), 2);
  CHECK_EQ(fixture.layout.columnOf(stub(1)), 0);
  CHECK_EQ(fixture.layout.columnOf(stub(2)), 1);
}

// consume and expel
UMBRIEL_TEST(consumeLeftStacksIntoThePreviousColumn) {
  Fixture fixture;
  fixture.addColumns(2);

  CHECK(fixture.layout.consume(stub(1), -1));
  CHECK_EQ(fixture.layout.columns().size(), size_t{1});
  CHECK_EQ(fixture.layout.columnOf(stub(1)), 0);
  CHECK_EQ(fixture.layout.rowOf(stub(1)), 1);
  // The emptied source column is dropped, not left behind.
  CHECK_EQ(fixture.layout.columns()[0].views.size(), size_t{2});
  CHECK_EQ(fixture.layout.columns()[0].heightWeights.size(), size_t{2});
}

UMBRIEL_TEST(aWindowMovedIntoAColumnTakesAnEvenShare) {
  Fixture fixture;
  fixture.addColumns(4);
  CHECK(fixture.layout.consume(stub(1), -1));
  CHECK(fixture.layout.consume(stub(2), -1));
  CHECK(fixture.layout.setHeightFraction(stub(0), 0.6));
  CHECK(fixture.layout.setHeightFraction(stub(1), 0.15));
  fixture.layout.arrange(kUsable);

  CHECK(fixture.layout.consumeFrom(stub(3), -1));
  View* consumed = fixture.layout.columns()[0].views.front();
  CHECK(fixture.layout.consume(consumed, 1));
  fixture.layout.arrange(kUsable);

  const Column& column = fixture.layout.columns()[1];
  CHECK_EQ(column.views.size(), size_t{3});
  for (View* view : column.views) {
    CHECK_NEAR(fixture.layout.targetBox(view).height, fixture.layout.targetBox(stub(3)).height, 1);
  }
}

UMBRIEL_TEST(aWindowLeftAloneSplitsEvenlyWithTheNextOne) {
  Fixture fixture;
  fixture.addColumns(3);
  CHECK(fixture.layout.consume(stub(1), -1));
  CHECK(fixture.layout.setHeightFraction(stub(0), 0.2));
  fixture.layout.removeView(stub(1));

  CHECK(fixture.layout.consume(stub(2), -1));
  fixture.layout.arrange(kUsable);
  CHECK_NEAR(fixture.layout.targetBox(stub(0)).height, fixture.layout.targetBox(stub(2)).height, 1);
}

UMBRIEL_TEST(anExpelledWindowSplitsEvenlyWithTheNextOne) {
  Fixture fixture;
  fixture.addColumns(3);
  CHECK(fixture.layout.consume(stub(1), -1));
  CHECK(fixture.layout.setHeightFraction(stub(1), 0.8));
  CHECK(fixture.layout.expel(stub(1), 1));

  CHECK(fixture.layout.consume(stub(2), -1));
  fixture.layout.arrange(kUsable);
  CHECK_NEAR(fixture.layout.targetBox(stub(1)).height, fixture.layout.targetBox(stub(2)).height, 1);
}

UMBRIEL_TEST(aWindowLeftAloneKeepsTheFreeSpaceAroundIt) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.consume(stub(1), -1));
  CHECK(fixture.layout.setHeightFraction(stub(0), 0.2));
  CHECK(fixture.layout.setBottomGapWeight(0, 0.5));
  const double weight = fixture.layout.heightWeight(0, 0);

  fixture.layout.removeView(stub(1));
  CHECK_NEAR(fixture.layout.heightFraction(stub(0)), weight / (weight + 0.5), 1e-9);
}

UMBRIEL_TEST(consumeLeftFailsOnTheFirstColumn) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(!fixture.layout.consume(stub(0), -1));
  CHECK_EQ(fixture.layout.columns().size(), size_t{2});
}

UMBRIEL_TEST(consumeRightStacksIntoTheNextColumn) {
  Fixture fixture;
  fixture.addColumns(2);

  CHECK(fixture.layout.consume(stub(0), 1));
  CHECK_EQ(fixture.layout.columns().size(), size_t{1});
  CHECK_EQ(fixture.layout.columnOf(stub(0)), 0);
  CHECK_EQ(fixture.layout.rowOf(stub(0)), 1);
}

UMBRIEL_TEST(expelRightUndoesConsumeLeft) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.setWidthFraction(0, 1.0 / 3));
  CHECK(fixture.layout.setWidthFraction(1, 2.0 / 3));
  CHECK(fixture.layout.consume(stub(1), -1));
  CHECK(fixture.layout.expel(stub(1), 1));

  CHECK_EQ(fixture.layout.columns().size(), size_t{2});
  CHECK_EQ(fixture.layout.columnOf(stub(0)), 0);
  CHECK_EQ(fixture.layout.columnOf(stub(1)), 1);
  CHECK_EQ(fixture.layout.columns()[0].widthFrac, 1.0 / 3);
  CHECK_EQ(fixture.layout.columns()[1].widthFrac, 2.0 / 3);
}

UMBRIEL_TEST(expelLeftUndoesConsumeRight) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.consume(stub(0), 1));
  CHECK(fixture.layout.expel(stub(0), -1));

  CHECK_EQ(fixture.layout.columns().size(), size_t{2});
  CHECK_EQ(fixture.layout.columnOf(stub(0)), 0);
  CHECK_EQ(fixture.layout.columnOf(stub(1)), 1);
}

UMBRIEL_TEST(expelForgetsTheExtentOfARemovedRow) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.setWidthFraction(1, 2.0 / 3));
  CHECK(fixture.layout.consume(stub(1), -1));
  fixture.layout.removeView(stub(1));
  fixture.layout.insertViewIntoColumn(stub(1), 0, 1);
  CHECK(fixture.layout.expel(stub(1), 1));

  CHECK_EQ(fixture.layout.columns()[1].widthFrac, 0.5);
}

UMBRIEL_TEST(expelRestoresTheExtentAFullWidthColumnHadBefore) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.setWidthFraction(1, 1.0 / 3));
  CHECK(fixture.layout.toggleFullWidth(1));
  CHECK(fixture.layout.consume(stub(1), -1));
  CHECK(fixture.layout.expel(stub(1), 1));

  CHECK_EQ(fixture.layout.columns()[1].widthFrac, 1.0 / 3);
  CHECK(!fixture.layout.isFullWidth(1));
}

UMBRIEL_TEST(expelUndoesConsumeFromForTheResidentRow) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.setWidthFraction(0, 1.0 / 3));
  CHECK(fixture.layout.setWidthFraction(1, 1.0 / 3));
  CHECK(fixture.layout.consumeFrom(stub(0), 1));
  CHECK(fixture.layout.expel(stub(0), 1));

  CHECK_EQ(fixture.layout.columns().size(), size_t{2});
  CHECK_EQ(fixture.layout.columns()[0].widthFrac, 1.0 / 3);
  CHECK_EQ(fixture.layout.columns()[1].widthFrac, 1.0 / 3);
}

UMBRIEL_TEST(expelUndoesConsumeFromForThePulledRow) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.setWidthFraction(0, 1.0 / 3));
  CHECK(fixture.layout.setWidthFraction(1, 2.0 / 3));
  CHECK(fixture.layout.consumeFrom(stub(0), 1));
  CHECK(fixture.layout.expel(stub(1), 1));

  CHECK_EQ(fixture.layout.columns().size(), size_t{2});
  CHECK_EQ(fixture.layout.columns()[0].widthFrac, 1.0 / 3);
  CHECK_EQ(fixture.layout.columns()[1].widthFrac, 2.0 / 3);
}

UMBRIEL_TEST(expelRestoresExtentRememberedBeforeALaterResize) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.setWidthFraction(0, 1.0 / 3));
  CHECK(fixture.layout.setWidthFraction(1, 1.0 / 3));
  CHECK(fixture.layout.consumeFrom(stub(0), 1));
  CHECK(fixture.layout.setWidthFraction(0, 0.6));
  CHECK(fixture.layout.expel(stub(0), 1));

  CHECK_EQ(fixture.layout.columns()[0].widthFrac, 0.6);
  CHECK_EQ(fixture.layout.columns()[1].widthFrac, 1.0 / 3);
}

UMBRIEL_TEST(rowLeftAloneRemembersItsResizedColumn) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.setWidthFraction(0, 1.0 / 3));
  CHECK(fixture.layout.setWidthFraction(1, 1.0 / 3));
  CHECK(fixture.layout.consumeFrom(stub(0), 1));
  CHECK(fixture.layout.expel(stub(1), 1));
  CHECK(fixture.layout.setWidthFraction(0, 0.6));
  CHECK(fixture.layout.consumeFrom(stub(0), 1));
  CHECK(fixture.layout.expel(stub(0), 1));

  CHECK_EQ(fixture.layout.columns()[1].widthFrac, 0.6);
}

UMBRIEL_TEST(expelWithoutRememberedExtentInheritsSourceWidth) {
  Fixture fixture;
  fixture.addColumns(1);
  CHECK(fixture.layout.setWidthFraction(0, 0.3));
  fixture.layout.insertViewIntoColumn(stub(2), 0, 1);
  CHECK(fixture.layout.expel(stub(2), 1));

  CHECK_EQ(fixture.layout.columns().size(), size_t{2});
  CHECK_EQ(fixture.layout.columns()[0].widthFrac, 0.3);
  CHECK_EQ(fixture.layout.columns()[1].widthFrac, 0.3);
}

UMBRIEL_TEST(expelFromAFullWidthColumnInheritsItsSavedWidth) {
  Fixture fixture;
  fixture.addColumns(1);
  CHECK(fixture.layout.setWidthFraction(0, 1.0 / 3));
  CHECK(fixture.layout.toggleFullWidth(0));
  fixture.layout.insertViewIntoColumn(stub(2), 0, 1);
  CHECK(fixture.layout.expel(stub(2), 1));

  CHECK_EQ(fixture.layout.columns().size(), size_t{2});
  CHECK_EQ(fixture.layout.columns()[0].widthFrac, 1.0);
  CHECK_EQ(fixture.layout.columns()[1].widthFrac, 1.0 / 3);
  CHECK(!fixture.layout.isFullWidth(1));
}

UMBRIEL_TEST(expelRightFailsOnASingleViewColumn) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(!fixture.layout.expel(stub(0), 1));
  CHECK_EQ(fixture.layout.columns().size(), size_t{2});
}

// height math
UMBRIEL_TEST(setHeightFractionResizesAStackedRow) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.consume(stub(1), -1));

  CHECK(fixture.layout.setHeightFraction(stub(1), 0.7));
  CHECK_NEAR(fixture.layout.heightFraction(stub(1)), 0.7, 1e-9);
  fixture.layout.arrange(kUsable);

  const int stackCross = kUsable.height - 2 * fixture.config.edgePad - fixture.config.totalGap;
  CHECK_NEAR(fixture.layout.targetBox(stub(1)).height, static_cast<int>(std::lround(0.7 * stackCross)), 1);
}

UMBRIEL_TEST(setHeightFractionShrinksASoloRowFromItsBottomEdge) {
  Fixture fixture;
  fixture.addColumns(1);
  CHECK_NEAR(fixture.layout.heightFraction(stub(0)), 1.0, 1e-9);

  CHECK(fixture.layout.setHeightFraction(stub(0), 1.0 / 3));
  CHECK_NEAR(fixture.layout.heightFraction(stub(0)), 1.0 / 3, 1e-9);
  fixture.layout.arrange(kUsable);

  // A row with no sibling uses the gap-weight model the pointer resize uses. With no gap established yet the window
  // keeps its top edge, so the freed space collects below it, where the column's next window goes.
  const int stackCross = kUsable.height - 2 * fixture.config.edgePad;
  const wlr_box box = fixture.layout.targetBox(stub(0));
  CHECK_NEAR(box.height, static_cast<int>(std::lround(stackCross / 3.0)), 1);
  CHECK_EQ(box.y, fixture.config.edgePad);
  CHECK_NEAR(fixture.layout.topGapWeight(0), 0.0, 1e-9);

  // Back to full height, gaps cleared.
  CHECK(fixture.layout.setHeightFraction(stub(0), 1.0));
  CHECK_NEAR(fixture.layout.heightFraction(stub(0)), 1.0, 1e-9);
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).height, stackCross);
}

UMBRIEL_TEST(aSecondRowTakesTheSpaceASoloRowFreed) {
  // Why the top edge is kept: the space below a shrunk lone window is where the next window in the column lands, at
  // the size the user made room for.
  Fixture fixture;
  fixture.addColumns(1);
  CHECK(fixture.layout.setHeightFraction(stub(0), 1.0 / 3));
  fixture.layout.arrange(kUsable);
  const int soloHeight = fixture.layout.targetBox(stub(0)).height;

  fixture.layout.insertViewIntoColumn(stub(1), 0, 1);
  fixture.layout.arrange(kUsable);

  const wlr_box first = fixture.layout.targetBox(stub(0));
  const wlr_box second = fixture.layout.targetBox(stub(1));
  const int stackCross = kUsable.height - 2 * fixture.config.edgePad - fixture.config.totalGap;
  CHECK_EQ(first.y, fixture.config.edgePad);
  CHECK_NEAR(first.height, soloHeight, 2);
  CHECK_EQ(second.y, first.y + first.height + fixture.config.totalGap);
  CHECK_EQ(second.height, stackCross - first.height);
}

UMBRIEL_TEST(consumeIntoAColumnTakesTheSpaceItsRowFreed) {
  // Consuming a neighbour is the other way a second window reaches the column, so it claims the freed space too.
  // Carrying the incoming row's old weight in beside the gap would leave a dead band at the column's bottom.
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.setHeightFraction(stub(0), 1.0 / 3));
  fixture.layout.arrange(kUsable);
  const int soloHeight = fixture.layout.targetBox(stub(0)).height;

  CHECK(fixture.layout.consume(stub(1), -1));
  CHECK_NEAR(fixture.layout.bottomGapWeight(0), 0.0, 1e-9);
  fixture.layout.arrange(kUsable);

  const wlr_box first = fixture.layout.targetBox(stub(0));
  const wlr_box second = fixture.layout.targetBox(stub(1));
  const int stackCross = kUsable.height - 2 * fixture.config.edgePad - fixture.config.totalGap;
  CHECK_NEAR(first.height, soloHeight, 2);
  CHECK_EQ(second.y, first.y + first.height + fixture.config.totalGap);
  CHECK_EQ(second.height, stackCross - first.height);
}

UMBRIEL_TEST(soloRowHeightFractionReportsPointerDrivenEdgeGaps) {
  // What the pointer leaves behind must be what the cycle action reads, otherwise cycling from a mouse-resized solo
  // window starts from the wrong preset.
  Fixture fixture;
  fixture.addColumns(1);
  CHECK(fixture.layout.setBottomGapWeight(0, 1.0));

  CHECK_NEAR(fixture.layout.heightFraction(stub(0)), 0.5, 1e-9);
  // The setter preserves the anchor the drag established: all remaining weight stays in the bottom gap.
  CHECK(fixture.layout.setHeightFraction(stub(0), 0.25));
  CHECK_NEAR(fixture.layout.heightFraction(stub(0)), 0.25, 1e-9);
  CHECK_NEAR(fixture.layout.topGapWeight(0), 0.0, 1e-9);
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).y, fixture.config.edgePad);
}

UMBRIEL_TEST(moveViewVerticalReordersWithinAColumn) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.consume(stub(1), -1));
  CHECK_EQ(fixture.layout.rowOf(stub(1)), 1);

  CHECK(fixture.layout.moveViewVertical(stub(1), -1));
  CHECK_EQ(fixture.layout.rowOf(stub(1)), 0);
  CHECK_EQ(fixture.layout.rowOf(stub(0)), 1);

  // Already at the top edge.
  CHECK(!fixture.layout.moveViewVertical(stub(1), -1));
}

UMBRIEL_TEST(swapViewsAcrossColumnsKeepsGeometryWithTheSlots) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.setWidthFraction(0, 1.0 / 3.0));
  CHECK(fixture.layout.setWidthFraction(1, 2.0 / 3.0));
  fixture.layout.arrange(kUsable);
  const wlr_box firstSlot = fixture.layout.targetBox(stub(0));
  const wlr_box secondSlot = fixture.layout.targetBox(stub(1));

  CHECK(fixture.layout.swapViews(stub(0), stub(1)));
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.columnOf(stub(1)), 0);
  CHECK_EQ(fixture.layout.targetBox(stub(1)).x, firstSlot.x);
  CHECK_EQ(fixture.layout.targetBox(stub(1)).width, firstSlot.width);
  CHECK_EQ(fixture.layout.columnOf(stub(0)), 1);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).x, secondSlot.x);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).width, secondSlot.width);
}

// width math
UMBRIEL_TEST(halfWidthColumnMatchesTheGapAwareFormula) {
  Fixture fixture;
  fixture.addColumns(1);
  // round(0.5 * (1260 + 12)) - 12 = 636 - 12 = 624
  CHECK_EQ(fixture.layout.columnWidth(0, kViewport), 624);
}

UMBRIEL_TEST(twoHalfColumnsTileExactlyAcrossTheViewport) {
  Fixture fixture;
  fixture.addColumns(2);
  const int a = fixture.layout.columnWidth(0, kViewport);
  const int b = fixture.layout.columnWidth(1, kViewport);
  // Sum of widths plus the single inter-column gap fills the viewport exactly.
  CHECK_EQ(a + b + fixture.config.totalGap, kViewport);
}

UMBRIEL_TEST(oddGapHalfColumnsTileExactlyWithoutFocusScroll) {
  Fixture fixture;
  fixture.config.gap = 5;
  fixture.config.totalGap = 9;
  fixture.config.edgePad = 7;
  constexpr int viewport = 1280 - 2 * 7;
  fixture.addColumns(2);

  const int first = fixture.layout.columnWidth(0, viewport);
  const int second = fixture.layout.columnWidth(1, viewport);
  CHECK_EQ(first + fixture.config.totalGap + second, viewport);

  fixture.layout.setScroll(0.0);
  fixture.layout.ensureVisible(1, viewport);
  CHECK_EQ(fixture.layout.scroll(), 0.0);
  fixture.layout.ensureVisible(0, viewport);
  CHECK_EQ(fixture.layout.scroll(), 0.0);
}

UMBRIEL_TEST(threeThirdColumnsTileExactlyAcrossTheViewport) {
  Fixture fixture;
  fixture.addColumns(3);
  for (int i = 0; i < 3; ++i) {
    CHECK(fixture.layout.setWidthFraction(i, 1.0 / 3));
  }
  int total = 0;
  for (int i = 0; i < 3; ++i) {
    total += fixture.layout.columnWidth(i, kViewport);
  }
  // Two inter-column gaps for three columns.
  CHECK_EQ(total + 2 * fixture.config.totalGap, kViewport);
}

UMBRIEL_TEST(columnXAccumulatesWidthsAndGaps) {
  Fixture fixture;
  fixture.addColumns(2);
  const int first = fixture.layout.columnWidth(0, kViewport);
  CHECK_EQ(fixture.layout.columnX(0, kViewport), 0);
  CHECK_EQ(fixture.layout.columnX(1, kViewport), first + fixture.config.totalGap);
}

UMBRIEL_TEST(aNarrowRowIsCentered) {
  Fixture fixture;
  fixture.addColumns(1);
  CHECK(fixture.layout.setWidthFraction(0, 1.0 / 3));
  const int width = fixture.layout.columnWidth(0, kViewport);
  // Leftover space is split evenly rather than piled on the right.
  CHECK_EQ(fixture.layout.columnX(0, kViewport), (kViewport - width) / 2);
}

UMBRIEL_TEST(aNarrowRowRestsWhereTheAlignmentPutsIt) {
  for (const auto direction : {ScrollingDirection::Horizontal, ScrollingDirection::Vertical}) {
    const bool vertical = direction == ScrollingDirection::Vertical;
    const int viewport = vertical ? kUsable.height - 2 * 10 : kViewport;
    for (const UnderfullStripAlign align :
         {UnderfullStripAlign::Start, UnderfullStripAlign::Left, UnderfullStripAlign::Right, UnderfullStripAlign::Top,
          UnderfullStripAlign::Bottom, UnderfullStripAlign::Center}) {
      Fixture fixture(direction);
      fixture.config.scrolling.underfullStrip = align;
      fixture.addColumns(1);
      CHECK(fixture.layout.setWidthFraction(0, 1.0 / 3));
      const int slack = viewport - fixture.layout.columnWidth(0, viewport);
      int expected = slack / 2;
      if (align == UnderfullStripAlign::Start
          || (!vertical && align == UnderfullStripAlign::Left)
          || (vertical && align == UnderfullStripAlign::Top)) {
        expected = 0;
      } else if (
          (!vertical && align == UnderfullStripAlign::Right) || (vertical && align == UnderfullStripAlign::Bottom)
      ) {
        expected = slack;
      }
      CHECK_EQ(fixture.layout.columnX(0, viewport), expected);
    }
  }
}

UMBRIEL_TEST(horizontalResizeRecentersAnUnderfullStripImmediately) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.setWidthFraction(0, 1.0 / 3));
  CHECK(fixture.layout.setWidthFraction(1, 1.0 / 3));
  fixture.layout.arrange(kUsable);

  const int firstXBefore = fixture.layout.targetBox(stub(0)).x;
  const wlr_box secondBefore = fixture.layout.targetBox(stub(1));
  const int rightBefore = secondBefore.x + secondBefore.width;

  auto resize = fixture.layout.beginResize(stub(1), WLR_EDGE_RIGHT, kUsable);
  CHECK(resize != nullptr);
  resize->applyDelta(100.0, 0.0, kUsable);
  fixture.layout.arrange(kUsable);

  const int firstXAfter = fixture.layout.targetBox(stub(0)).x;
  const wlr_box secondAfter = fixture.layout.targetBox(stub(1));
  CHECK_EQ(firstXAfter, firstXBefore - 100);
  CHECK_EQ(secondAfter.x + secondAfter.width, rightBefore + 100);
  // Both margins match: the strip is centered.
  CHECK_NEAR(
      firstXAfter - fixture.config.edgePad, kUsable.width - fixture.config.edgePad - secondAfter.x - secondAfter.width,
      1
  );
}

UMBRIEL_TEST(aResizeLimitedToTheViewportStopsAtTheMaximizedWidth) {
  for (const bool limited : {false, true}) {
    Fixture fixture;
    fixture.addColumns(1);
    fixture.layout.arrange(kUsable);
    auto resize = fixture.layout.beginResize(stub(0), WLR_EDGE_RIGHT, kUsable);
    CHECK(resize != nullptr);
    if (resize == nullptr) {
      return;
    }
    if (limited) {
      resize->limitToViewport();
    }
    resize->applyDelta(2000.0, 0.0, kUsable);
    fixture.layout.arrange(kUsable);
    const int width = fixture.layout.targetBox(stub(0)).width;
    CHECK(limited ? width == kViewport : width > kViewport);
  }
}

UMBRIEL_TEST(leadingEdgeResizeLeavesThePreviousColumnAtItsSize) {
  for (const bool vertical : {false, true}) {
    Fixture fixture(vertical ? ScrollingDirection::Vertical : ScrollingDirection::Horizontal);
    fixture.addColumns(2);
    fixture.layout.arrange(kUsable);
    const auto extent = [vertical](wlr_box box) { return vertical ? box.height : box.width; };
    const auto end = [vertical](wlr_box box) { return vertical ? box.y + box.height : box.x + box.width; };
    const wlr_box previous = fixture.layout.targetBox(stub(0));
    const wlr_box current = fixture.layout.targetBox(stub(1));
    auto resize = fixture.layout.beginResize(stub(1), vertical ? WLR_EDGE_TOP : WLR_EDGE_LEFT, kUsable);
    CHECK(resize != nullptr);
    for (const int delta : {-80, 60, 0}) {
      resize->applyDelta(vertical ? 0 : delta, vertical ? delta : 0, kUsable);
      fixture.layout.arrange(kUsable);
      CHECK_EQ(extent(fixture.layout.targetBox(stub(0))), extent(previous));
      CHECK_EQ(extent(fixture.layout.targetBox(stub(1))), extent(current) - delta);
      CHECK_EQ(end(fixture.layout.targetBox(stub(1))), end(current));
    }
  }
}

UMBRIEL_TEST(leadingEdgeOfACenteredUnderfullStripFollowsThePointerPastTheViewport) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.setWidthFraction(0, 0.15));
  CHECK(fixture.layout.setWidthFraction(1, 0.25));
  fixture.layout.arrange(kUsable);
  const wlr_box previous = fixture.layout.targetBox(stub(0));
  const wlr_box current = fixture.layout.targetBox(stub(1));

  auto resize = fixture.layout.beginResize(stub(1), WLR_EDGE_LEFT, kUsable);
  CHECK(resize != nullptr);
  // The strip outgrows the viewport at -500 and fits again at the others.
  for (const int delta : {-80, -500, 40, 0}) {
    resize->applyDelta(delta, 0.0, kUsable);
    fixture.layout.arrange(kUsable);
    CHECK_EQ(fixture.layout.targetBox(stub(0)).width, previous.width);
    CHECK_NEAR(fixture.layout.targetBox(stub(1)).x, current.x + delta, 1);
  }
}

UMBRIEL_TEST(splitStepsTradeColumnExtentFromEitherSide) {
  for (const bool vertical : {false, true}) {
    Fixture fixture(vertical ? ScrollingDirection::Vertical : ScrollingDirection::Horizontal);
    fixture.addColumns(3);
    for (int column = 0; column < 3; ++column) {
      CHECK(fixture.layout.setWidthFraction(column, 0.3));
    }
    fixture.layout.arrange(kUsable);
    const uint32_t startEdge = vertical ? WLR_EDGE_TOP : WLR_EDGE_LEFT;
    const uint32_t endEdge = vertical ? WLR_EDGE_BOTTOM : WLR_EDGE_RIGHT;
    const auto start = [&](int id) {
      const wlr_box box = fixture.layout.targetBox(stub(id));
      return vertical ? box.y : box.x;
    };
    const auto end = [&](int id) {
      const wlr_box box = fixture.layout.targetBox(stub(id));
      return vertical ? box.y + box.height : box.x + box.width;
    };
    // Moves the divider between the first two columns, seen from `id`.
    const auto step = [&](int id, uint32_t preferred, double travel) {
      const std::array outer{start(0), end(1), start(2), end(2)};
      const int divider = end(0);
      auto resize =
          fixture.layout.beginSplitResize(stub(id), preferred, preferred == startEdge ? endEdge : startEdge, kUsable);
      CHECK(resize != nullptr);
      if (resize == nullptr) {
        return 0;
      }
      resize->applyDelta(vertical ? 0.0 : travel, vertical ? travel : 0.0, kUsable);
      fixture.layout.arrange(kUsable);
      CHECK((outer == std::array{start(0), end(1), start(2), end(2)}));
      return end(0) - divider;
    };
    CHECK_EQ(step(0, startEdge, -20), -20);
    CHECK_EQ(step(1, startEdge, -20), -20);
    CHECK_EQ(step(0, endEdge, 20), 20);
    // The divider stops at the first column's minimum and leaves it on the next step back.
    CHECK(step(1, startEdge, -10000) < 0);
    CHECK_EQ(step(1, startEdge, -20), 0);
    CHECK_EQ(step(0, endEdge, 20), 20);
  }
}

UMBRIEL_TEST(splitStepsLeaveFullWidthColumnsAlone) {
  Fixture fixture;
  fixture.addColumns(2);
  fixture.layout.insertViewIntoColumn(stub(2), 0, 1);
  fixture.layout.toggleFullWidth(0);
  fixture.layout.arrange(kUsable);
  for (const int id : {0, 1}) {
    CHECK(fixture.layout.beginSplitResize(stub(id), WLR_EDGE_LEFT, WLR_EDGE_RIGHT, kUsable) == nullptr);
  }
  // The row divider inside the maximized column still moves, and the column stays maximized.
  const int height = fixture.layout.targetBox(stub(0)).height;
  auto resize = fixture.layout.beginSplitResize(stub(2), WLR_EDGE_BOTTOM, WLR_EDGE_TOP, kUsable);
  CHECK(resize != nullptr);
  if (resize != nullptr) {
    resize->applyDelta(0.0, 20.0, kUsable);
  }
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.isFullWidth(0));
  CHECK_EQ(fixture.layout.targetBox(stub(0)).height, height + 20);
}

UMBRIEL_TEST(resizingAColumnCenteredInAnUnderfullStripHoldsTheOppositeEdge) {
  for (const bool leading : {true, false}) {
    Fixture fixture;
    fixture.addColumns(2);
    CHECK(fixture.layout.setWidthFraction(0, 0.15));
    CHECK(fixture.layout.setWidthFraction(1, 0.25));
    CHECK(fixture.layout.centerColumn(1, kViewport));
    fixture.layout.arrange(kUsable);
    const wlr_box before = fixture.layout.targetBox(stub(1));

    auto resize = fixture.layout.beginResize(stub(1), leading ? WLR_EDGE_LEFT : WLR_EDGE_RIGHT, kUsable);
    CHECK(resize != nullptr);
    for (const int delta : {0, 60, -60}) {
      resize->applyDelta(delta, 0.0, kUsable);
      fixture.layout.arrange(kUsable);
      const wlr_box dragged = fixture.layout.targetBox(stub(1));
      CHECK_EQ(dragged.x, before.x + (leading ? delta : 0));
      CHECK_EQ(dragged.x + dragged.width, before.x + before.width + (leading ? 0 : delta));
    }
    const wlr_box dragged = fixture.layout.targetBox(stub(1));
    fixture.layout.reevaluateColumn(1, kViewport);
    fixture.layout.arrange(kUsable);
    CHECK_EQ(fixture.layout.targetBox(stub(1)).x, dragged.x);
  }
}

UMBRIEL_TEST(leadingEdgeResizeKeepsACenteredRest) {
  Fixture fixture;
  fixture.addColumns(3);
  CHECK(fixture.layout.centerColumn(2, kViewport));
  fixture.layout.arrange(kUsable);
  const wlr_box before = fixture.layout.targetBox(stub(2));

  auto resize = fixture.layout.beginResize(stub(2), WLR_EDGE_LEFT, kUsable);
  CHECK(resize != nullptr);
  resize->applyDelta(-80.0, 0.0, kUsable);
  fixture.layout.reevaluateColumn(2, kViewport);
  fixture.layout.arrange(kUsable);
  const wlr_box after = fixture.layout.targetBox(stub(2));
  CHECK_EQ(after.x, before.x - 80);
  CHECK_EQ(after.x + after.width, before.x + before.width);
}

UMBRIEL_TEST(middleOfPartiallyOffscreenColumnGrabsNothing) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.setWidthFraction(0, 0.5));
  CHECK(fixture.layout.setWidthFraction(1, 0.667));
  fixture.layout.arrange(kUsable);

  CHECK_EQ(fixture.layout.resizeEdgesAt(stub(1), 1000, 360), 0U);
}

UMBRIEL_TEST(rightThirdGrabsTheRightEdgeEvenNearACorner) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.setWidthFraction(0, 0.5));
  CHECK(fixture.layout.setWidthFraction(1, 0.667));
  fixture.layout.arrange(kUsable);

  CHECK_EQ(fixture.layout.resizeEdgesAt(stub(1), 1210, 100), static_cast<uint32_t>(WLR_EDGE_RIGHT | WLR_EDGE_TOP));
}

UMBRIEL_TEST(resizeEdgesComeFromTileThirds) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.setWidthFraction(0, 0.5));
  CHECK(fixture.layout.setWidthFraction(1, 0.667));
  fixture.layout.arrange(kUsable);

  CHECK_EQ(fixture.layout.resizeEdgesAt(stub(1), 1220, 360), static_cast<uint32_t>(WLR_EDGE_RIGHT));
  CHECK_EQ(fixture.layout.resizeEdgesAt(stub(1), 700, 360), static_cast<uint32_t>(WLR_EDGE_LEFT));
  CHECK_EQ(fixture.layout.resizeEdgesAt(stub(1), 700, 650), static_cast<uint32_t>(WLR_EDGE_LEFT | WLR_EDGE_BOTTOM));
}

UMBRIEL_TEST(resizeEdgesAtUsesLiveScrollPresentationOffset) {
  Fixture fixture;
  fixture.addColumns(3);
  CHECK(fixture.layout.setWidthFraction(0, 0.5));
  CHECK(fixture.layout.setWidthFraction(1, 0.5));
  CHECK(fixture.layout.setWidthFraction(2, 0.5));
  fixture.layout.arrange(kUsable);

  // Shift the strip left by 300 px via interactive scroll without moving the resting base.
  fixture.layout.setInteractiveScroll(300.0);
  const wlr_box resting = fixture.layout.targetBox(stub(1));
  const int presentedRight = resting.x - 300 + resting.width - 20;
  CHECK_EQ(fixture.layout.resizeEdgesAt(stub(1), presentedRight, 360), static_cast<uint32_t>(WLR_EDGE_RIGHT));
}

UMBRIEL_TEST(onlyAnEdgeDragMovesTheFirstColumnLeftEdgeWhichReturnsToTheStart) {
  Fixture fixture;
  fixture.config.scrolling.underfullStrip = UnderfullStripAlign::Start;
  fixture.addColumns(1);
  fixture.layout.arrange(kUsable);
  const wlr_box before = fixture.layout.targetBox(stub(0));
  CHECK_EQ(fixture.layout.sanitizeResizeEdges(stub(0), WLR_EDGE_LEFT), 0U);
  CHECK_EQ(fixture.layout.sanitizeEdgeDragEdges(stub(0), WLR_EDGE_LEFT), static_cast<uint32_t>(WLR_EDGE_LEFT));

  auto resize = fixture.layout.beginResize(stub(0), WLR_EDGE_LEFT, kUsable);
  CHECK(resize != nullptr);
  if (resize == nullptr) {
    return;
  }
  resize->applyDelta(150.0, 0.0, kUsable);
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).x, before.x + 150);

  fixture.layout.reevaluateColumn(0, kViewport);
  fixture.layout.arrange(kUsable);
  const wlr_box after = fixture.layout.targetBox(stub(0));
  CHECK_EQ(after.x, before.x);
  CHECK_EQ(after.width, before.width - 150);
}

UMBRIEL_TEST(closingTheStartGapSlidesTheRowUp) {
  Fixture fixture;
  fixture.addColumns(1);
  fixture.layout.arrange(kUsable);
  const wlr_box before = fixture.layout.targetBox(stub(0));
  auto resize = fixture.layout.beginResize(stub(0), WLR_EDGE_TOP, kUsable);
  CHECK(resize != nullptr);
  if (resize == nullptr) {
    return;
  }
  resize->applyDelta(0.0, 150.0, kUsable);
  fixture.layout.arrange(kUsable);
  const wlr_box dragged = fixture.layout.targetBox(stub(0));
  CHECK_EQ(dragged.y, before.y + 150);

  resize->closeStartGap();
  fixture.layout.arrange(kUsable);
  const wlr_box after = fixture.layout.targetBox(stub(0));
  CHECK_EQ(after.y, before.y);
  CHECK_EQ(after.height, dragged.height);
}

UMBRIEL_TEST(lastColumnRightEdgeStaysFixedOnAFittingEndAlignedStrip) {
  Fixture fixture;
  fixture.config.scrolling.underfullStrip = UnderfullStripAlign::Right;
  fixture.addColumns(1);
  fixture.layout.arrange(kUsable);
  const wlr_box box = fixture.layout.targetBox(stub(0));
  const int right = box.x + box.width;
  CHECK_EQ(fixture.layout.resizeEdgesAt(stub(0), right - 1, 360), 0U);
  CHECK_EQ(fixture.layout.resizeEdgesAt(stub(0), box.x + 1, 360), static_cast<uint32_t>(WLR_EDGE_LEFT));
  CHECK_EQ(fixture.layout.sanitizeEdgeDragEdges(stub(0), WLR_EDGE_RIGHT), static_cast<uint32_t>(WLR_EDGE_RIGHT));

  // Once the strip overflows there is no anchored rest left, so the trailing edge resizes again.
  CHECK(fixture.layout.setWidthFraction(0, 1.5));
  fixture.layout.arrange(kUsable);
  const wlr_box wide = fixture.layout.targetBox(stub(0));
  const uint32_t edges = fixture.layout.resizeEdgesAt(stub(0), wide.x + wide.width - 1, 360);
  CHECK((edges & WLR_EDGE_RIGHT) != 0);
}

UMBRIEL_TEST(interiorTrailingResizeOnEndAlignedStripKeepsNeighborAndReturnsToEdge) {
  for (const auto direction : {ScrollingDirection::Horizontal, ScrollingDirection::Vertical}) {
    const bool vertical = direction == ScrollingDirection::Vertical;
    Fixture fixture(direction);
    fixture.config.scrolling.underfullStrip = vertical ? UnderfullStripAlign::Bottom : UnderfullStripAlign::Right;
    fixture.addColumns(2);
    CHECK(fixture.layout.setWidthFraction(0, 0.25));
    CHECK(fixture.layout.setWidthFraction(1, 0.25));
    fixture.layout.arrange(kUsable);

    const auto primaryPos = [vertical](const wlr_box& box) { return vertical ? box.y : box.x; };
    const auto primarySize = [vertical](const wlr_box& box) { return vertical ? box.height : box.width; };
    const int viewport = (vertical ? kUsable.height : kUsable.width) - 2 * fixture.config.edgePad;
    const uint32_t endEdge = vertical ? WLR_EDGE_BOTTOM : WLR_EDGE_RIGHT;

    const wlr_box firstBefore = fixture.layout.targetBox(stub(0));
    const wlr_box secondBefore = fixture.layout.targetBox(stub(1));
    const int stripEnd = primaryPos(secondBefore) + primarySize(secondBefore);

    auto resize = fixture.layout.beginResize(stub(0), endEdge, kUsable);
    CHECK(resize != nullptr);
    if (resize == nullptr) {
      return;
    }
    resize->applyDelta(vertical ? 0.0 : 40.0, vertical ? 40.0 : 0.0, kUsable);
    fixture.layout.arrange(kUsable);

    const wlr_box firstDragged = fixture.layout.targetBox(stub(0));
    const wlr_box secondDragged = fixture.layout.targetBox(stub(1));
    CHECK_EQ(primarySize(firstDragged), primarySize(firstBefore) + 40);
    CHECK_EQ(primarySize(secondDragged), primarySize(secondBefore));
    CHECK_EQ(
        primaryPos(firstDragged) + primarySize(firstDragged), primaryPos(firstBefore) + primarySize(firstBefore) + 40
    );

    fixture.layout.reevaluateColumn(0, viewport);
    fixture.layout.arrange(kUsable);

    const wlr_box firstAfter = fixture.layout.targetBox(stub(0));
    const wlr_box secondAfter = fixture.layout.targetBox(stub(1));
    CHECK_EQ(primarySize(firstAfter), primarySize(firstBefore) + 40);
    CHECK_EQ(primarySize(secondAfter), primarySize(secondBefore));
    CHECK_EQ(primaryPos(secondAfter) + primarySize(secondAfter), stripEnd);
  }
}

UMBRIEL_TEST(centeredEndAlignedResizeTracksTheLeadingEdgeThroughOverflow) {
  Fixture fixture;
  fixture.config.scrolling.underfullStrip = UnderfullStripAlign::Right;
  fixture.addColumns(1);
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.centerColumn(0, kViewport));
  const auto left = [&] { return fixture.layout.columnX(0, kViewport) - fixture.layout.scroll(); };
  const double initial = left();
  auto resize = fixture.layout.beginResize(stub(0), WLR_EDGE_LEFT, kUsable);
  CHECK(resize != nullptr);
  for (int delta : {0, -1, -700, -1, 0}) {
    resize->applyDelta(delta, 0.0, kUsable);
    CHECK_EQ(left(), initial + delta);
  }
  CHECK(fixture.layout.centeredRest());
}

UMBRIEL_TEST(endAlignedUnderfullLeftwardResizeKeepsTheRightEdgeFixed) {
  Fixture fixture;
  fixture.config.scrolling.underfullStrip = UnderfullStripAlign::Right;
  fixture.addColumns(1);
  fixture.layout.arrange(kUsable);

  const wlr_box before = fixture.layout.targetBox(stub(0));
  auto resize = fixture.layout.beginResize(stub(0), WLR_EDGE_LEFT, kUsable);
  CHECK(resize != nullptr);
  resize->applyDelta(-100.0, 0.0, kUsable);
  fixture.layout.arrange(kUsable);

  const wlr_box after = fixture.layout.targetBox(stub(0));
  CHECK_EQ(after.x + after.width, before.x + before.width);
  CHECK_EQ(after.x, before.x - 100);
  CHECK_EQ(after.width, before.width + 100);
  CHECK_EQ(fixture.layout.scroll(), 0.0);
}

UMBRIEL_TEST(widthFractionsAreClamped) {
  Fixture fixture;
  fixture.addColumns(1);
  CHECK(fixture.layout.setWidthFraction(0, 5.0));
  CHECK(fixture.layout.widthFraction(0) == 4.0);
  CHECK(fixture.layout.setWidthFraction(0, -1.0));
  CHECK(fixture.layout.widthFraction(0) > 0.0);
  // Out-of-range column indices are rejected, not clamped into a neighbour.
  CHECK(!fixture.layout.setWidthFraction(7, 0.5));
  CHECK(!fixture.layout.setWidthFraction(-1, 0.5));
}

UMBRIEL_TEST(cycleWidthWalksThePresets) {
  Fixture fixture;
  fixture.addColumns(1);
  CHECK(fixture.layout.setWidthFraction(0, 1.0 / 3));

  CHECK(fixture.layout.cycleWidth(0, 1));
  const double second = fixture.layout.widthFraction(0);
  CHECK_NEAR(second, 0.5, 1e-6);

  CHECK(fixture.layout.cycleWidth(0, 1));
  CHECK_NEAR(fixture.layout.widthFraction(0), 2.0 / 3, 1e-6);

  // Wraps back to the first preset.
  CHECK(fixture.layout.cycleWidth(0, 1));
  CHECK_NEAR(fixture.layout.widthFraction(0), 1.0 / 3, 1e-6);
}

UMBRIEL_TEST(cycleWidthBackWalksThePresetsInReverse) {
  Fixture fixture;
  fixture.addColumns(1);
  CHECK(fixture.layout.setWidthFraction(0, 2.0 / 3));

  CHECK(fixture.layout.cycleWidth(0, -1));
  CHECK_NEAR(fixture.layout.widthFraction(0), 0.5, 1e-6);

  CHECK(fixture.layout.cycleWidth(0, -1));
  CHECK_NEAR(fixture.layout.widthFraction(0), 1.0 / 3, 1e-6);

  // Wraps back to the last preset.
  CHECK(fixture.layout.cycleWidth(0, -1));
  CHECK_NEAR(fixture.layout.widthFraction(0), 2.0 / 3, 1e-6);
}

UMBRIEL_TEST(toggleFullWidthRestoresThePreviousFraction) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.setWidthFraction(0, 1.0 / 3));
  const double before = fixture.layout.widthFraction(0);

  // The return value is "is now full width", not "succeeded". Unlike
  // setWidthFraction, an out-of-range index and a restore both return false.
  CHECK(fixture.layout.toggleFullWidth(0));
  CHECK(fixture.layout.isFullWidth(0));
  CHECK(fixture.layout.widthFraction(0) > before);

  CHECK(!fixture.layout.toggleFullWidth(0));
  CHECK(!fixture.layout.isFullWidth(0));
  CHECK_NEAR(fixture.layout.widthFraction(0), before, 1e-6);

  CHECK(!fixture.layout.toggleFullWidth(9));
}

UMBRIEL_TEST(toggleFullWidthKeepsLaterColumnWidths) {
  Fixture fixture;
  fixture.config.scrolling.defaultExtentFraction = 0.4;
  fixture.addColumns(4);
  std::array<int, 3> before{};
  for (int i = 1; i < 4; ++i) {
    before[static_cast<size_t>(i - 1)] = fixture.layout.columnWidth(i, kViewport);
  }

  CHECK(fixture.layout.toggleFullWidth(0));
  CHECK_EQ(fixture.layout.columnWidth(0, kViewport), kViewport);
  for (int i = 1; i < 4; ++i) {
    CHECK_EQ(fixture.layout.columnWidth(i, kViewport), before[static_cast<size_t>(i - 1)]);
  }
}

UMBRIEL_TEST(clearFullWidthStateDropsTheRestorePoint) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.toggleFullWidth(0));
  CHECK(fixture.layout.isFullWidth(0));
  fixture.layout.clearFullWidthState(0);
  CHECK(!fixture.layout.isFullWidth(0));
}

// constraints
UMBRIEL_TEST(clientMinWidthWidensAColumn) {
  Fixture fixture;
  fixture.addColumns(1);
  CHECK(fixture.layout.setWidthFraction(0, 1.0 / 3));
  const int unconstrained = fixture.layout.columnWidth(0, kViewport);

  fixture.layout.setConstraints([](const View*) { return LayoutConstraints{.minWidth = 900}; });
  CHECK(fixture.layout.columnWidth(0, kViewport) > unconstrained);
  CHECK_EQ(fixture.layout.columnWidth(0, kViewport), 900);
}

UMBRIEL_TEST(widthStepsStartFromTheClientMinimum) {
  Fixture fixture;
  fixture.addColumns(1);
  CHECK(fixture.layout.setWidthFraction(0, 1.0 / 3));
  CHECK_NEAR(fixture.layout.steppableWidthFraction(0, kViewport), 1.0 / 3, 1e-9);

  fixture.layout.setConstraints([](const View*) { return LayoutConstraints{.minWidth = 900}; });
  CHECK(fixture.layout.setWidthFraction(0, 0.1));
  const double atMinimum = fixture.layout.steppableWidthFraction(0, kViewport);
  CHECK(atMinimum > 0.1);
  CHECK(fixture.layout.setWidthFraction(0, atMinimum));
  CHECK_EQ(fixture.layout.columnWidth(0, kViewport), 900);
}

UMBRIEL_TEST(clientMaxWidthNarrowsAColumn) {
  Fixture fixture;
  fixture.addColumns(1);
  fixture.layout.setConstraints([](const View*) { return LayoutConstraints{.maxWidth = 300}; });
  CHECK_EQ(fixture.layout.columnWidth(0, kViewport), 300);
}

UMBRIEL_TEST(constraintsNeverExceedTheViewport) {
  Fixture fixture;
  fixture.addColumns(1);
  fixture.layout.setConstraints([](const View*) { return LayoutConstraints{.minWidth = 99999}; });
  CHECK_EQ(fixture.layout.columnWidth(0, kViewport), kViewport);
}

UMBRIEL_TEST(clientMinHintKeepsAWideColumnAtItsOwnExtent) {
  Fixture fixture;
  fixture.addColumns(1);
  fixture.layout.setConstraints([](const View*) { return LayoutConstraints{.minWidth = 99999}; });
  CHECK(fixture.layout.setWidthFraction(0, 2.0));
  CHECK_EQ(fixture.layout.columnWidth(0, kViewport), 2532);
}

UMBRIEL_TEST(clientMaxHintCapsAWideColumn) {
  Fixture fixture;
  fixture.addColumns(1);
  fixture.layout.setConstraints([](const View*) { return LayoutConstraints{.maxWidth = 2000}; });
  CHECK(fixture.layout.setWidthFraction(0, 2.0));
  CHECK_EQ(fixture.layout.columnWidth(0, kViewport), 2000);
}

UMBRIEL_TEST(fullscreenColumnFillsTheUsableAreaIgnoringFractions) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.setWidthFraction(0, 1.0 / 3));
  fixture.layout.setConstraints([](const View* view) { return LayoutConstraints{.fullscreen = view == stub(0)}; });
  CHECK_EQ(fixture.layout.columnWidth(0, kViewport), kViewport + 2 * fixture.config.edgePad);
  CHECK(fixture.layout.isFullWidth(0));
  // The other column is untouched.
  CHECK(!fixture.layout.isFullWidth(1));
}

UMBRIEL_TEST(maximizedToEdgesColumnFillsTheUsableAreaIgnoringFractions) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.setWidthFraction(0, 1.0 / 3));
  fixture.layout.setConstraints([](const View* view) {
    return LayoutConstraints{.maximizedToEdges = view == stub(0)};
  });
  CHECK_EQ(fixture.layout.columnWidth(0, kViewport), kViewport + 2 * fixture.config.edgePad);
  CHECK(fixture.layout.isFullWidth(0));
  CHECK(!fixture.layout.isFullWidth(1));
}

// A column that fills the viewport is presented against the usable area rather than the strut-inset strip, so the
// strip has to reserve the strut band the window bleeds into. Without that reservation the next column keeps its old
// offset and the window paints over it.
UMBRIEL_TEST(aFillingColumnReservesTheStrutBandItBleedsInto) {
  Fixture fixture;
  fixture.config.struts = {.left = 17, .right = 23};
  fixture.addColumns(2);
  CHECK(fixture.layout.setWidthFraction(1, 0.5));
  fixture.layout.setConstraints([](const View* view) {
    return LayoutConstraints{.maximizedToEdges = view == stub(0)};
  });
  const int filling = kViewport + 2 * fixture.config.edgePad;
  const int border = fixture.config.totalGap - fixture.config.edgePad;
  CHECK_EQ(fixture.layout.columnWidth(0, kViewport), filling);
  // Struts less the border the window does not draw.
  CHECK_EQ(fixture.layout.columnX(0, kViewport), 17 - border);
  CHECK_EQ(fixture.layout.columnX(1, kViewport), 17 - border + filling + fixture.config.totalGap + 23 - border);
}

UMBRIEL_TEST(aFillingColumnInAVerticalStripReservesTheTopAndBottomStruts) {
  Fixture fixture(ScrollingDirection::Vertical);
  fixture.config.struts = {.left = 17, .right = 23, .top = 31, .bottom = 41};
  fixture.addColumns(2);
  CHECK(fixture.layout.setWidthFraction(1, 0.5));
  fixture.layout.setConstraints([](const View* view) { return LayoutConstraints{.fullscreen = view == stub(0)}; });
  const int filling = kVerticalViewport + 2 * fixture.config.edgePad;
  const int border = fixture.config.totalGap - fixture.config.edgePad;
  CHECK_EQ(fixture.layout.columnX(0, kVerticalViewport), 31 - border);
  CHECK_EQ(fixture.layout.columnX(1, kVerticalViewport), 31 - border + filling + fixture.config.totalGap + 41 - border);
}

// A filling window has no border, so a neighbor's content sits one gap plus the neighbor's own border from it.
UMBRIEL_TEST(aFillingColumnSitsOneGapFromItsBorderedNeighbors) {
  for (const bool withStruts : {false, true}) {
    for (const int gap : {0, 8}) {
      Fixture fixture;
      fixture.config.gap = gap;
      fixture.config.totalGap = gap + 4;
      fixture.config.edgePad = gap + 2;
      if (withStruts) {
        fixture.config.struts = {.left = 17, .right = 23};
      }
      const int viewport = kUsable.width - 2 * fixture.config.edgePad;
      const int border = 2;
      fixture.addColumns(3);
      fixture.layout.setConstraints([](const View* view) {
        return LayoutConstraints{.maximizedToEdges = view == stub(1)};
      });
      const int windowStart = fixture.layout.columnX(1, viewport) - fixture.config.struts.left;
      const int windowEnd =
          fixture.layout.columnX(1, viewport) + fixture.layout.columnWidth(1, viewport) + fixture.config.struts.right;
      const int previousEnd = fixture.layout.columnX(0, viewport) + fixture.layout.columnWidth(0, viewport);
      CHECK_EQ(windowStart - previousEnd, gap + border);
      CHECK_EQ(fixture.layout.columnX(2, viewport) - windowEnd, gap + border);
    }
  }
}

UMBRIEL_TEST(fullscreenReservesExclusiveZonesInAdditionToStruts) {
  for (const auto direction : {ScrollingDirection::Horizontal, ScrollingDirection::Vertical}) {
    Fixture fixture(direction);
    fixture.config.struts = {.left = 17, .right = 23, .top = 31, .bottom = 41};
    fixture.addColumns(3);
    fixture.layout.setConstraints([](const View* view) {
      return LayoutConstraints{
          .fullscreen = view == stub(1),
          .fullscreenInsets = {.left = 160, .right = 120, .top = 40, .bottom = 50},
      };
    });
    const bool vertical = direction == ScrollingDirection::Vertical;
    const int viewport = vertical ? kVerticalViewport : kViewport;
    const int border = fixture.config.totalGap - fixture.config.edgePad;
    const int before = (vertical ? 31 + 40 : 17 + 160) - border;
    const int after = (vertical ? 41 + 50 : 23 + 120) - border;
    const int leading = fixture.layout.columnWidth(0, viewport) + fixture.config.totalGap;
    const int filling = viewport + 2 * fixture.config.edgePad;
    CHECK_EQ(fixture.layout.columnX(1, viewport), leading + before);
    CHECK_EQ(fixture.layout.columnX(2, viewport), leading + before + filling + fixture.config.totalGap + after);
  }
}

UMBRIEL_TEST(preservedFullWidthSurvivesEdgeMaximizeToggle) {
  Fixture fixture;
  fixture.addColumns(1);
  CHECK(fixture.layout.setWidthFraction(0, 0.5));
  CHECK(fixture.layout.toggleFullWidth(0));

  fixture.layout.setConstraints([](const View* view) {
    return LayoutConstraints{.maximizedToEdges = view == stub(0)};
  });
  CHECK_EQ(fixture.layout.columnWidth(0, kViewport), kViewport + 2 * fixture.config.edgePad);

  fixture.layout.setConstraints([](const View*) { return LayoutConstraints{}; });
  CHECK(fixture.layout.isFullWidth(0));
  CHECK_EQ(fixture.layout.columnWidth(0, kViewport), kViewport);
  CHECK(!fixture.layout.toggleFullWidth(0));
  CHECK_NEAR(fixture.layout.widthFraction(0), 0.5, 1e-6);
}

UMBRIEL_TEST(unsetConstraintsMeanUnconstrained) {
  Fixture fixture;
  fixture.addColumns(1);
  // No setConstraints call at all: the layout must still produce sane geometry.
  CHECK_EQ(fixture.layout.columnWidth(0, kViewport), 624);
  CHECK(!fixture.layout.isFullWidth(0));
}

// initial sizing
UMBRIEL_TEST(initialSizeMatchesWhatArrangeWillAssign) {
  // The invariant: the size a view is configured with before it joins the layout must equal the size the layout gives
  // it once it has. Any drift and the client's first buffer is wrong and the window resizes on first paint.
  Fixture fixture;
  const Layout::InitialSize initial = fixture.layout.initialSize(kUsable, false, std::nullopt, std::nullopt, nullptr);

  fixture.addColumns(1);
  fixture.layout.arrange(kUsable);
  const wlr_box arranged = fixture.layout.targetBox(stub(0));

  CHECK_EQ(initial.width, arranged.width);
  CHECK_EQ(initial.height, arranged.height);
}

UMBRIEL_TEST(initialSizeHonoursARuleExtentFraction) {
  Fixture fixture;
  const Layout::InitialSize initial = fixture.layout.initialSize(kUsable, false, 1.0 / 3, std::nullopt, nullptr);

  fixture.addColumns(1);
  CHECK(fixture.layout.setWidthFraction(0, 1.0 / 3));
  fixture.layout.arrange(kUsable);

  CHECK_EQ(initial.width, fixture.layout.targetBox(stub(0)).width);
  CHECK(initial.width < fixture.layout.initialSize(kUsable, false, std::nullopt, std::nullopt, nullptr).width);
}

UMBRIEL_TEST(initialSizeUsesTheDefaultFractionWhenNoRuleApplies) {
  Fixture fixture;
  CHECK_EQ(fixture.layout.initialSize(kUsable, false, std::nullopt, std::nullopt, nullptr).width, 624);
  CHECK_EQ(fixture.layout.initialSize(kUsable, false, std::nullopt, std::nullopt, nullptr).height, 700);
}

UMBRIEL_TEST(initialSizeLeavesTheScrollAxisUnconstrainedWhenNoDefaultIsSet) {
  Fixture horizontal;
  horizontal.config.scrolling.defaultExtentFraction.reset();
  const Layout::InitialSize horizontalSize =
      horizontal.layout.initialSize(kUsable, false, std::nullopt, std::nullopt, nullptr);
  CHECK_EQ(horizontalSize.width, 0);
  CHECK_EQ(horizontalSize.height, 700);

  Fixture vertical(ScrollingDirection::Vertical);
  vertical.config.scrolling.defaultExtentFraction.reset();
  const Layout::InitialSize verticalSize =
      vertical.layout.initialSize(kUsable, false, std::nullopt, std::nullopt, nullptr);
  CHECK_EQ(verticalSize.width, 1260);
  CHECK_EQ(verticalSize.height, 0);
}

UMBRIEL_TEST(initialSizeHonoursAPixelExtentWithoutAFractionDefault) {
  Fixture horizontal;
  horizontal.config.scrolling.defaultExtentFraction.reset();
  const Layout::InitialSize horizontalSize = horizontal.layout.initialSize(kUsable, false, std::nullopt, 800, nullptr);
  CHECK_EQ(horizontalSize.width, 800);
  CHECK_EQ(horizontalSize.height, 700);

  Fixture vertical(ScrollingDirection::Vertical);
  vertical.config.scrolling.defaultExtentFraction.reset();
  const Layout::InitialSize verticalSize = vertical.layout.initialSize(kUsable, false, std::nullopt, 300, nullptr);
  CHECK_EQ(verticalSize.width, 1260);
  CHECK_EQ(verticalSize.height, 300);
}

UMBRIEL_TEST(mappedClientWidthCanBecomeTheColumnWidth) {
  Fixture fixture;
  fixture.addColumns(1);
  CHECK(fixture.layout.setWidthFromPixels(0, kViewport, 800));
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).width, 800);
}

// scrolling
UMBRIEL_TEST(maxScrollIsZeroWhileEverythingFits) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK_EQ(fixture.layout.maxScroll(kViewport), 0);
}

UMBRIEL_TEST(maxScrollGrowsWithOverflowingColumns) {
  Fixture fixture;
  fixture.addColumns(6);
  CHECK(fixture.layout.maxScroll(kViewport) > 0);
}

// Re-anchoring when a column closes off-screen: removing a column left of the viewport must not shift the visible
// strip. These pin that compensation and the cases where there is deliberately none.

// Screen position of a column: layout coordinate minus the scroll offset.
int screenX(const ScrollingLayout& layout, int column) {
  return layout.columnX(column, kViewport) - static_cast<int>(std::lround(layout.scroll()));
}

UMBRIEL_TEST(removingAColumnLeftOfTheViewportDoesNotMoveTheVisibleOnes) {
  Fixture fixture;
  fixture.addColumns(3);
  // Scrolled fully right: column 0 (0..624) sits entirely left of the viewport,
  // which starts at 636.
  fixture.layout.setScroll(636);
  const int before = screenX(fixture.layout, 1);

  const double shift = fixture.layout.scrollShiftForColumnRemoval(0, kViewport);
  fixture.layout.removeView(stub(0));
  fixture.layout.setScroll(fixture.layout.scroll() - shift);

  // That survivor is index 0 now. It must be exactly where it was on screen.
  CHECK_EQ(screenX(fixture.layout, 0), before);
}

UMBRIEL_TEST(theShiftIsTheColumnWidthPlusOneGap) {
  Fixture fixture;
  fixture.addColumns(3);
  fixture.layout.setScroll(636);
  // 624 wide + 12 of gap: the whole span the column occupied.
  CHECK_EQ(fixture.layout.scrollShiftForColumnRemoval(0, kViewport), 636.0);
}

UMBRIEL_TEST(closingAnOffScreenFillingColumnCompensatesItsBleedToo) {
  Fixture fixture;
  fixture.config.struts = {.left = 17, .right = 23};
  fixture.addColumns(3);
  fixture.layout.setConstraints([](const View* view) {
    return LayoutConstraints{.maximizedToEdges = view == stub(0)};
  });
  // The whole span column 0 held: struts less the border, column and gap.
  const double span = (17 - 2) + (kViewport + 2 * fixture.config.edgePad) + fixture.config.totalGap + (23 - 2);
  fixture.layout.setScroll(span);
  const int before = screenX(fixture.layout, 1);

  const double shift = fixture.layout.scrollShiftForColumnRemoval(0, kViewport);
  CHECK_EQ(shift, span);
  fixture.layout.removeView(stub(0));
  fixture.layout.setScroll(fixture.layout.scroll() - shift);

  CHECK_EQ(screenX(fixture.layout, 0), before);
}

UMBRIEL_TEST(aColumnAtTheViewportEdgeIsNotCompensated) {
  Fixture fixture;
  fixture.addColumns(3);
  fixture.layout.setScroll(0);
  // Nothing of it is hidden, so the strip closing up is in plain sight and is
  // exactly what closing a visible window should look like.
  CHECK_EQ(fixture.layout.scrollShiftForColumnRemoval(0, kViewport), 0.0);
}

UMBRIEL_TEST(aPartlyHiddenColumnIsCompensatedByTheHiddenPart) {
  Fixture fixture;
  fixture.addColumns(3);
  fixture.layout.setScroll(300);
  // The compensation grows with how much is off-screen rather than switching on
  // at the edge, so there is no jump as the column scrolls out of view.
  CHECK_EQ(fixture.layout.scrollShiftForColumnRemoval(0, kViewport), 300.0);
}

UMBRIEL_TEST(aColumnRightOfTheViewportIsNotCompensated) {
  Fixture fixture;
  fixture.addColumns(3);
  fixture.layout.setScroll(0);
  // Nothing left of the viewport moves when a column further right closes.
  CHECK_EQ(fixture.layout.scrollShiftForColumnRemoval(2, kViewport), 0.0);
}

UMBRIEL_TEST(losingOneRowOfAStackShiftsNothing) {
  Fixture fixture;
  fixture.addColumns(3);
  // Stack view 1 onto column 0, so removing it leaves the column standing.
  fixture.layout.consume(stub(1), -1);
  fixture.layout.setScroll(636);
  CHECK_EQ(fixture.layout.scrollShiftForColumnRemoval(0, kViewport), 0.0);
}

UMBRIEL_TEST(anOutOfRangeColumnShiftsNothing) {
  Fixture fixture;
  fixture.addColumns(3);
  fixture.layout.setScroll(636);
  CHECK_EQ(fixture.layout.scrollShiftForColumnRemoval(-1, kViewport), 0.0);
  CHECK_EQ(fixture.layout.scrollShiftForColumnRemoval(99, kViewport), 0.0);
  CHECK_EQ(fixture.layout.scrollShiftForColumnRemoval(0, 0), 0.0);
}

UMBRIEL_TEST(setScrollStoresVerbatimAndDoesNotClamp) {
  // setScroll is a raw setter; callers clamp to [0, maxScroll] themselves (see Server::executeAction,
  // layout-scroll-*). Unclamped overscroll parks the strip past an edge.
  Fixture fixture;
  fixture.addColumns(6);

  fixture.layout.setScroll(-500);
  CHECK_EQ(fixture.layout.scroll(), -500.0);

  fixture.layout.setScroll(1e9);
  CHECK_EQ(fixture.layout.scroll(), 1e9);

  // maxScroll is the bound callers are expected to apply.
  CHECK(fixture.layout.maxScroll(kViewport) > 0);
}

UMBRIEL_TEST(ensureVisibleStaysWithinTheScrollRange) {
  // ensureVisible does clamp, unlike setScroll.
  Fixture fixture;
  fixture.addColumns(6);
  for (int column = 0; column < 6; ++column) {
    fixture.layout.ensureVisible(column, kViewport);
    CHECK(fixture.layout.scroll() >= 0.0);
    CHECK(fixture.layout.scroll() <= static_cast<double>(fixture.layout.maxScroll(kViewport)));
  }
}

UMBRIEL_TEST(ensureVisibleReachesBothEnds) {
  Fixture fixture;
  fixture.addColumns(6);

  fixture.layout.ensureVisible(5, kViewport);
  const double atLast = fixture.layout.scroll();
  CHECK(atLast > 0.0);

  fixture.layout.ensureVisible(0, kViewport);
  CHECK_EQ(fixture.layout.scroll(), 0.0);
}

UMBRIEL_TEST(snapVisibleTargetsRequestedColumn) {
  Fixture fixture;
  fixture.addColumns(6);
  constexpr int column = 3;

  fixture.layout.setScroll(0);
  fixture.layout.snapVisible(column, kViewport);

  CHECK_EQ(fixture.layout.scroll(), static_cast<double>(fixture.layout.columnX(column, kViewport)));
}

UMBRIEL_TEST(snapVisibleCentersFullWidthColumn) {
  Fixture fixture;
  fixture.addColumns(3);
  fixture.layout.setConstraints([](const View* view) { return LayoutConstraints{.fullscreen = view == stub(1)}; });
  constexpr int column = 1;
  const auto expected = static_cast<double>(fixture.layout.columnX(column, kViewport) + fixture.config.edgePad);

  fixture.layout.setScroll(0);
  fixture.layout.snapVisible(column, kViewport);

  CHECK_EQ(fixture.layout.scroll(), expected);
}

// A gesture released onto a fullscreen column rests covering the viewport, not with an edge pad of strip showing on
// either side of it.
UMBRIEL_TEST(snapScrollsCoverTheViewportWithAFullscreenColumn) {
  Fixture fixture;
  fixture.addColumns(2);
  fixture.layout.setConstraints([](const View* view) { return LayoutConstraints{.fullscreen = view == stub(1)}; });
  const auto cover = static_cast<double>(fixture.layout.columnX(1, kViewport) + fixture.config.edgePad);
  CHECK(cover < static_cast<double>(fixture.layout.maxScroll(kViewport)));

  const std::array<double, 2> snaps = fixture.layout.snapScrolls(1, kViewport);
  CHECK_EQ(snaps[0], cover);
  CHECK_EQ(snaps[1], cover);
}

UMBRIEL_TEST(centerFocusedCentersAnInteriorColumn) {
  Fixture fixture;
  fixture.addColumns(3);
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::Always;

  fixture.layout.ensureVisible(1, kViewport);

  const int centeredX = fixture.layout.columnX(1, kViewport)
      + fixture.layout.columnWidth(1, kViewport) / 2
      - static_cast<int>(std::lround(fixture.layout.scroll()));
  CHECK_EQ(centeredX, kViewport / 2);
  CHECK(fixture.layout.centeredRest());
}

UMBRIEL_TEST(fullscreenRestoresACenteredColumn) {
  for (const bool closeNeighbor : {false, true}) {
    Fixture fixture;
    fixture.config.scrolling.defaultExtentFraction = 1.0 / 3;
    fixture.config.scrolling.centerFocused = CenterFocusedColumn::Always;
    fixture.addColumns(closeNeighbor ? 2 : 1);
    fixture.layout.activateColumn(0, kViewport);
    fixture.layout.arrange(kUsable);
    const wlr_box before = fixture.layout.targetBox(stub(0));
    CHECK_EQ(before.x, (kUsable.width - before.width) / 2);

    fixture.enterViewportFill(0, kViewport, fullscreenFirstView);
    fixture.layout.arrange(kUsable);
    CHECK_EQ(fixture.layout.targetBox(stub(0)).x, 0);
    if (closeNeighbor) {
      fixture.layout.removeView(stub(1));
      fixture.layout.arrange(kUsable);
    }

    fixture.leaveViewportFill(0, kViewport);
    fixture.layout.arrange(kUsable);
    CHECK_EQ(fixture.layout.targetBox(stub(0)).x, before.x);
  }
}

UMBRIEL_TEST(fullscreenRestoresCenterOnTheResizedViewport) {
  Fixture fixture;
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::Always;
  fixture.addColumns(1);
  fixture.layout.activateColumn(0, kViewport);
  fixture.enterViewportFill(0, kViewport, fullscreenFirstView);
  fixture.layout.arrange(kUsable);

  constexpr wlr_box larger{0, 0, 1920, 1080};
  const int viewport = larger.width - 2 * fixture.config.edgePad;
  fixture.layout.ensureVisible(0, viewport);
  fixture.layout.arrange(larger);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).width, larger.width);
  fixture.leaveViewportFill(0, viewport);
  fixture.layout.arrange(larger);
  const wlr_box restored = fixture.layout.targetBox(stub(0));
  CHECK_EQ(restored.x, (larger.width - restored.width) / 2);
}

UMBRIEL_TEST(fullscreenRechecksOverflowAfterAResize) {
  // The first column's minimum makes the pair overflow on the smaller output only.
  constexpr wlr_box larger{0, 0, 1920, 1080};
  const auto tiled = [](const View* view) { return LayoutConstraints{.minWidth = view == stub(0) ? 800 : 1}; };
  for (const bool manual : {false, true}) {
    Fixture fixture;
    fixture.config.scrolling.centerFocused = CenterFocusedColumn::OnOverflow;
    fixture.addColumns(2);
    fixture.layout.setConstraints(tiled);
    fixture.layout.activateColumn(1, kViewport);
    fixture.layout.activateColumn(0, kViewport);
    CHECK(fixture.layout.centeredRest());
    if (manual) {
      CHECK(fixture.layout.centerColumn(0, kViewport));
    }

    const auto resizeWhileFullscreen = [&](const wlr_box& from, const wlr_box& to) {
      const int pad = 2 * fixture.config.edgePad;
      fixture.enterViewportFill(0, from.width - pad, fullscreenFirstView);
      fixture.layout.arrange(from);
      fixture.layout.ensureVisible(0, to.width - pad);
      fixture.layout.arrange(to);
      fixture.leaveViewportFill(0, to.width - pad, tiled);
      fixture.layout.arrange(to);
      return fixture.layout.targetBox(stub(0));
    };

    // Only a manual column-center should keep the pair apart.
    const wlr_box first = resizeWhileFullscreen(kUsable, larger);
    CHECK_EQ(first.x, manual ? (larger.width - first.width) / 2 : fixture.config.edgePad);
    CHECK_EQ(fixture.layout.centeredRest(), manual);

    const wlr_box restored = resizeWhileFullscreen(larger, kUsable);
    CHECK_EQ(restored.x, (kUsable.width - restored.width) / 2);
    CHECK(fixture.layout.centeredRest());
  }
}

UMBRIEL_TEST(fullscreenUsesTheReloadedCenteringPolicy) {
  for (const bool enable : {false, true}) {
    Fixture fixture;
    fixture.config.scrolling.centerFocused = enable ? CenterFocusedColumn::Never : CenterFocusedColumn::Always;
    fixture.addColumns(2);
    fixture.layout.activateColumn(0, kViewport);
    fixture.enterViewportFill(0, kViewport, fullscreenFirstView);
    fixture.layout.arrange(kUsable);

    fixture.config.scrolling.centerFocused = enable ? CenterFocusedColumn::Always : CenterFocusedColumn::Never;
    fixture.layout.reconcileFocusedColumn(0, kViewport);
    fixture.layout.arrange(kUsable);
    fixture.leaveViewportFill(0, kViewport);
    fixture.layout.arrange(kUsable);
    const wlr_box restored = fixture.layout.targetBox(stub(0));
    CHECK_EQ(restored.x, enable ? (kUsable.width - restored.width) / 2 : fixture.config.edgePad);
    CHECK_EQ(fixture.layout.centeredRest(), enable);
  }
}

UMBRIEL_TEST(fullscreenRestoresTheCenterWhenTheTitleBarReturns) {
  Fixture fixture(ScrollingDirection::Vertical);
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::Always;
  fixture.addColumns(1);
  const auto tiled = [](const View*) { return LayoutConstraints{.minHeight = 400 + 28}; };
  fixture.layout.setConstraints(tiled);
  fixture.layout.activateColumn(0, kVerticalViewport);
  fixture.layout.arrange(kUsable);
  const int before = fixture.layout.targetBox(stub(0)).y;

  fixture.enterViewportFill(0, kVerticalViewport, [](const View*) {
    return LayoutConstraints{.minHeight = 400, .fullscreen = true};
  });
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).height, kUsable.height);

  fixture.leaveViewportFill(0, kVerticalViewport, tiled);
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).y, before);
}

UMBRIEL_TEST(maximizeRestoresManualCenteringAfterAMove) {
  for (const int width : {400, 1800}) {
    Fixture fixture;
    fixture.addColumns(2);
    CHECK(fixture.layout.setWidthFromPixels(0, kViewport, width));
    CHECK(fixture.layout.setWidthFromPixels(1, kViewport, 400));
    fixture.layout.arrange(kUsable);

    fixture.layout.moveColumn(0, 1);
    CHECK(fixture.layout.centerColumn(1, kViewport));
    CHECK(fixture.toggleMaximize(1, kViewport));
    fixture.layout.arrange(kUsable);
    CHECK_EQ(fixture.layout.targetBox(stub(0)).width, kViewport);

    CHECK(!fixture.toggleMaximize(1, kViewport));
    fixture.layout.arrange(kUsable);
    CHECK_EQ(fixture.layout.targetBox(stub(0)).x, (kUsable.width - width) / 2);
  }
}

UMBRIEL_TEST(maximizeSnapsNormallyWhenAClientLimitPreventsAFill) {
  Fixture fixture;
  fixture.addColumns(1);
  fixture.enterViewportFill(0, kViewport, fullscreenFirstView);
  fixture.layout.arrange(kUsable);
  fixture.leaveViewportFill(0, kViewport, [](const View*) { return LayoutConstraints{.maxWidth = 800}; });
  fixture.layout.arrange(kUsable);

  // The window now has a neighbor on either side. Its old position in the middle of the screen no longer applies.
  fixture.layout.insertView(stub(1), 0);
  fixture.layout.insertView(stub(2), 2);
  fixture.layout.activateColumn(1, kViewport);
  CHECK(fixture.toggleMaximize(1, kViewport));
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).width, 800);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).x, fixture.config.edgePad);
  CHECK(!fixture.toggleMaximize(1, kViewport));
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).x, fixture.config.edgePad);
}

UMBRIEL_TEST(cappedMaximizeDoesNotRestoreTheFullscreenPositionTwice) {
  Fixture fixture;
  fixture.addColumns(2);
  const auto capped = [](const View* view) { return LayoutConstraints{.maxWidth = view == stub(0) ? 800 : 0}; };
  fixture.layout.setConstraints(capped);
  fixture.layout.activateColumn(0, kViewport);
  CHECK(fixture.toggleMaximize(0, kViewport));
  CHECK(fixture.layout.centerColumn(0, kViewport));
  fixture.enterViewportFill(0, kViewport, fullscreenFirstView);
  fixture.layout.arrange(kUsable);
  fixture.leaveViewportFill(0, kViewport, capped);
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).x, (kUsable.width - 800) / 2);

  // Returning from the other column puts the capped window at the edge. Unmaximizing must leave it there.
  fixture.layout.activateColumn(1, kViewport);
  fixture.layout.activateColumn(0, kViewport);
  CHECK_EQ(fixture.layout.scroll(), 0.0);
  CHECK(!fixture.toggleMaximize(0, kViewport));
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).x, fixture.config.edgePad);
}

UMBRIEL_TEST(unfocusedMaximizeDoesNotReuseAnEarlierFullscreenPosition) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.centerColumn(0, kViewport));
  fixture.enterViewportFill(0, kViewport, fullscreenFirstView);
  fixture.layout.arrange(kUsable);
  fixture.leaveViewportFill(0, kViewport);
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.centeredRest());

  fixture.layout.activateColumn(1, kViewport);
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).x, fixture.config.edgePad);

  // A background client maximizes its column without taking focus or snapping the strip to it.
  CHECK(fixture.layout.toggleFullWidth(0));
  fixture.layout.reevaluateColumn(1, kViewport);
  fixture.layout.arrange(kUsable);
  fixture.layout.activateColumn(0, kViewport);
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).width, kViewport);
  CHECK(!fixture.toggleMaximize(0, kViewport));
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).x, fixture.config.edgePad);
}

UMBRIEL_TEST(fullscreenSkipsAnAlreadyMaximizedStripPosition) {
  Fixture fixture;
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::Always;
  fixture.addColumns(2);
  fixture.layout.activateColumn(0, kViewport);
  CHECK(fixture.layout.setWidthFraction(1, 2.0));

  // The second column maximizes without focus, so it has no earlier strip position to restore.
  CHECK(fixture.layout.toggleFullWidth(1));
  fixture.layout.activateColumn(1, kViewport);
  fixture.enterViewportFill(1, kViewport, fullscreenSecondView);
  fixture.layout.arrange(kUsable);
  fixture.leaveViewportFill(1, kViewport);
  CHECK(!fixture.toggleMaximize(1, kViewport));
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.targetBox(stub(1)).x, fixture.config.edgePad);
}

UMBRIEL_TEST(backgroundUnmaximizeKeepsTheRestOnlyWhileFullscreen) {
  for (const bool fullscreen : {false, true}) {
    Fixture fixture;
    fixture.addColumns(2);
    CHECK(fixture.layout.centerColumn(0, kViewport));
    const double centered = fixture.layout.scroll();
    CHECK(fixture.toggleMaximize(0, kViewport));
    if (fullscreen) {
      fixture.enterViewportFill(0, kViewport, fullscreenFirstView);
    }
    fixture.layout.activateColumn(1, kViewport);
    fixture.layout.arrange(kUsable);

    // Both client requests can arrive in one dispatch, with no arrange between them.
    CHECK(!fixture.layout.toggleFullWidth(0));
    fixture.layout.reevaluateColumn(1, kViewport);
    CHECK(fixture.layout.toggleFullWidth(0));
    fixture.layout.reevaluateColumn(1, kViewport);
    fixture.layout.arrange(kUsable);

    fixture.layout.activateColumn(0, kViewport);
    if (fullscreen) {
      fixture.leaveViewportFill(0, kViewport);
    }
    CHECK(!fixture.toggleMaximize(0, kViewport));
    CHECK_EQ(fixture.layout.scroll(), fullscreen ? centered : 0.0);
  }
}

UMBRIEL_TEST(eachViewportFillRestoresThePositionItLeft) {
  for (const bool resize : {false, true}) {
    Fixture fixture;
    fixture.addColumns(3);
    fixture.layout.activateColumn(0, kViewport);
    fixture.layout.activateColumn(1, kViewport);
    CHECK_EQ(fixture.layout.scroll(), 0.0);

    // Fullscreen over a maximized column must keep the rest from before both.
    CHECK(fixture.toggleMaximize(1, kViewport));
    fixture.layout.arrange(kUsable);
    CHECK(fixture.layout.scroll() > 0.0);
    fixture.enterViewportFill(1, kViewport, fullscreenSecondView);
    fixture.layout.arrange(kUsable);
    CHECK_EQ(fixture.layout.targetBox(stub(1)).width, kUsable.width);
    fixture.leaveViewportFill(1, kViewport);
    fixture.layout.arrange(kUsable);
    CHECK_EQ(fixture.layout.targetBox(stub(1)).width, kViewport);
    if (resize) {
      CHECK(fixture.layout.setWidthFraction(1, 0.5));
      fixture.layout.reevaluateColumn(1, kViewport);
    } else {
      CHECK(!fixture.toggleMaximize(1, kViewport));
      CHECK_EQ(fixture.layout.scroll(), 0.0);
    }

    // Center the restored column and enter fullscreen before the next frame.
    CHECK(fixture.layout.centerColumn(1, kViewport));
    fixture.enterViewportFill(1, kViewport, fullscreenSecondView);
    fixture.layout.arrange(kUsable);
    fixture.leaveViewportFill(1, kViewport);
    fixture.layout.arrange(kUsable);
    const wlr_box restored = fixture.layout.targetBox(stub(1));
    CHECK_EQ(restored.x, (kUsable.width - restored.width) / 2);
  }
}

UMBRIEL_TEST(centeringRestsOnWholePixelsWithAnOddLeftoverExtent) {
  Fixture fixture;
  fixture.addColumns(3);
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::Always;
  constexpr int width = 625;
  constexpr double halfMargin = (kViewport - width) / 2.0;

  for (const int column : {0, 1}) {
    CHECK(fixture.layout.setWidthFromPixels(column, kViewport, width));
    CHECK_EQ(fixture.layout.columnWidth(column, kViewport), width);
    const double expected = std::round(fixture.layout.columnX(column, kViewport) - halfMargin);

    fixture.layout.ensureVisible(column, kViewport);
    CHECK_EQ(fixture.layout.scroll(), expected);

    fixture.layout.setScroll(0.0);
    CHECK(fixture.layout.centerColumn(column, kViewport));
    CHECK_EQ(fixture.layout.scroll(), expected);
  }
}

UMBRIEL_TEST(scrollPresentationUsesFractionsOnlyDuringDirectManipulation) {
  Fixture fixture;
  fixture.addColumns(3);

  fixture.layout.setInteractiveScroll(100.75);
  CHECK_EQ(fixture.layout.scroll(), 100.75);
  CHECK_EQ(fixture.layout.scrollPresentationOffset(), -100.75);

  CHECK(fixture.layout.settleScroll());
  CHECK_EQ(fixture.layout.scroll(), 101.0);
  CHECK_EQ(fixture.layout.scrollPresentationOffset(), 0.0);
  CHECK_EQ(fixture.layout.consumeReleasedScrollOffset(), -100.75);
  CHECK_EQ(fixture.layout.consumeReleasedScrollOffset(), 0.0);
  CHECK(!fixture.layout.settleScroll());

  fixture.layout.setScroll(-100.5, true);
  CHECK_EQ(fixture.layout.scroll(), -101.0);
  CHECK_EQ(fixture.layout.scrollPresentationOffset(), 0.0);
  CHECK(fixture.layout.centeredRest());
}

UMBRIEL_TEST(centerFocusedAllowsEdgeColumnsToOverscroll) {
  Fixture fixture;
  fixture.addColumns(3);
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::Always;

  fixture.layout.ensureVisible(0, kViewport);
  CHECK(fixture.layout.scroll() < 0.0);

  fixture.layout.ensureVisible(2, kViewport);
  CHECK(fixture.layout.scroll() > static_cast<double>(fixture.layout.maxScroll(kViewport)));
}

UMBRIEL_TEST(disablingCenterFocusedReturnsTheFocusedColumnToTheScrollRange) {
  Fixture fixture;
  fixture.addColumns(3);
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::Always;
  fixture.layout.reconcileFocusedColumn(2, kViewport);
  CHECK(fixture.layout.scroll() > static_cast<double>(fixture.layout.maxScroll(kViewport)));

  fixture.config.scrolling.centerFocused = CenterFocusedColumn::Never;
  fixture.layout.reconcileFocusedColumn(2, kViewport);

  CHECK_EQ(fixture.layout.scroll(), static_cast<double>(fixture.layout.maxScroll(kViewport)));
  CHECK(!fixture.layout.centeredRest());
}

UMBRIEL_TEST(onOverflowCentersWhenTheColumnPairExceedsTheViewport) {
  Fixture fixture;
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::OnOverflow;
  fixture.addColumns(3);
  // Two 700 wide columns plus the gap between them overrun the 1260 viewport.
  for (int column = 0; column < 3; ++column) {
    CHECK(fixture.layout.setWidthFromPixels(column, kViewport, 700));
  }

  // The first activation only records where focus came from.
  fixture.layout.activateColumn(0, kViewport);
  fixture.layout.activateColumn(1, kViewport);

  const int centeredX = fixture.layout.columnX(1, kViewport)
      + fixture.layout.columnWidth(1, kViewport) / 2
      - static_cast<int>(std::lround(fixture.layout.scroll()));
  CHECK_EQ(centeredX, kViewport / 2);
  CHECK(fixture.layout.centeredRest());
}

UMBRIEL_TEST(onOverflowLeavesAFittingColumnPairAtTheEdge) {
  Fixture fixture;
  // Two 0.5-fraction columns and the gap between them fill the viewport exactly.
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::OnOverflow;
  fixture.addColumns(3);

  fixture.layout.activateColumn(0, kViewport);
  fixture.layout.activateColumn(1, kViewport);

  const int right = fixture.layout.columnX(1, kViewport) + fixture.layout.columnWidth(1, kViewport);
  CHECK_EQ(fixture.layout.scroll(), static_cast<double>(right - kViewport));
  CHECK(!fixture.layout.centeredRest());
}

// Focus moving left measures the pair by the neighbor on the right, whose width is the one that decides whether both
// fit. Measuring the target twice instead would call this pair 1012 wide and leave it uncentered.
UMBRIEL_TEST(onOverflowMeasuresTheRightHandColumnWhenFocusMovesLeft) {
  Fixture fixture;
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::OnOverflow;
  fixture.addColumns(3);
  CHECK(fixture.layout.setWidthFromPixels(0, kViewport, 500));
  CHECK(fixture.layout.setWidthFromPixels(1, kViewport, 500));
  CHECK(fixture.layout.setWidthFromPixels(2, kViewport, 800));

  // 500 + gap + 800 overruns the 1260 viewport, so stepping back onto column 1 centers it.
  fixture.layout.activateColumn(2, kViewport);
  fixture.layout.activateColumn(1, kViewport);

  const int centeredX = fixture.layout.columnX(1, kViewport)
      + fixture.layout.columnWidth(1, kViewport) / 2
      - static_cast<int>(std::lround(fixture.layout.scroll()));
  CHECK_EQ(centeredX, kViewport / 2);
  CHECK(fixture.layout.centeredRest());
}

// Closing an unfocused column to the left shifts the focused one down an index; the remembered side must follow it.
UMBRIEL_TEST(onOverflowCentersAfterAnUnfocusedLeftColumnCloses) {
  Fixture fixture;
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::OnOverflow;
  fixture.addColumns(4);
  for (int column = 0; column < 4; ++column) {
    CHECK(fixture.layout.setWidthFromPixels(column, kViewport, 700));
  }

  fixture.layout.activateColumn(1, kViewport);
  fixture.layout.removeView(stub(0));
  fixture.layout.activateColumn(1, kViewport);

  const int centeredX = fixture.layout.columnX(1, kViewport)
      + fixture.layout.columnWidth(1, kViewport) / 2
      - static_cast<int>(std::lround(fixture.layout.scroll()));
  CHECK_EQ(centeredX, kViewport / 2);
  CHECK(fixture.layout.centeredRest());
}

// A move keeps focus on the window and only changes its index, so OnOverflow needs the index the column came from.
// Without it the move falls back to a fit and the moved column stays off center.
UMBRIEL_TEST(onOverflowCentersAMovedColumn) {
  Fixture fixture;
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::OnOverflow;
  fixture.addColumns(3);
  for (int column = 0; column < 3; ++column) {
    CHECK(fixture.layout.setWidthFromPixels(column, kViewport, 700));
  }

  // column-move-to-first: 700 + gap + 700 overruns the 1260 viewport, so the move centers.
  fixture.layout.activateColumn(2, kViewport);
  fixture.layout.moveColumn(2, 0);
  fixture.layout.activateColumn(fixture.layout.columnOf(stub(2)), kViewport, 2);

  const int centeredX = fixture.layout.columnX(0, kViewport)
      + fixture.layout.columnWidth(0, kViewport) / 2
      - static_cast<int>(std::lround(fixture.layout.scroll()));
  CHECK_EQ(centeredX, kViewport / 2);
  CHECK(fixture.layout.centeredRest());
}

// Closing the focused column leaves no side of its own, so the survivor inherits the side the dying column was on and
// is judged against the column that took its place. The reveal focus triggers cannot do that while the dying column is
// still in the layout, so it only fits the survivor, and the removal re-judges it on the geometry it leaves.
UMBRIEL_TEST(onOverflowJudgesTheSurvivorOfAClosedColumnAgainstItsReplacement) {
  Fixture fixture;
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::OnOverflow;
  fixture.addColumns(3);
  for (int column = 0; column < 3; ++column) {
    CHECK(fixture.layout.setWidthFromPixels(column, kViewport, 700));
  }

  // Focusing column 1 centers it: 700 + gap + 700 overruns the 1260 viewport.
  fixture.layout.activateColumn(0, kViewport);
  fixture.layout.activateColumn(1, kViewport);
  CHECK_EQ(fixture.layout.scroll(), 432.0);

  // Closing column 1: focus falls to column 0, which only gets fitted while column 1 is still in the layout.
  fixture.layout.noteRemovalOfFocusedColumn(1);
  fixture.layout.activateColumn(0, kViewport);
  CHECK_EQ(fixture.layout.scroll(), 0.0);
  CHECK(!fixture.layout.centeredRest());

  // Column 2 took the removed column's place, and 700 + gap + 700 still overruns the viewport.
  fixture.layout.removeView(stub(1));
  fixture.layout.reevaluateAfterRemoval(0, kViewport);
  CHECK_EQ(fixture.layout.scroll(), -280.0);
  CHECK(fixture.layout.centeredRest());
}

// Removing the focused column can leave a lone survivor, which has no pair left to overflow against. Focus centering
// leaves it at the strip start, so the resolved strip alignment decides where it comes to rest.
UMBRIEL_TEST(onOverflowRestsTheLoneSurvivorOfARemovedColumnWhereTheAlignmentPutsIt) {
  for (const auto& [align, rest] :
       {std::pair{UnderfullStripAlign::Left, 0}, std::pair{UnderfullStripAlign::Center, 280},
        std::pair{UnderfullStripAlign::Right, 560}}) {
    Fixture fixture;
    fixture.config.scrolling.centerFocused = CenterFocusedColumn::OnOverflow;
    fixture.config.scrolling.underfullStrip = align;
    fixture.addColumns(2);
    for (int column = 0; column < 2; ++column) {
      CHECK(fixture.layout.setWidthFromPixels(column, kViewport, 700));
    }

    // 700 + gap + 700 overruns the 1260 viewport, so focusing column 0 from column 1 centers it.
    fixture.layout.activateColumn(1, kViewport);
    fixture.layout.activateColumn(0, kViewport);
    CHECK_EQ(fixture.layout.scroll(), -280.0);
    CHECK(fixture.layout.centeredRest());

    fixture.layout.noteRemovalOfFocusedColumn(0);
    fixture.layout.removeView(stub(0));
    fixture.layout.reevaluateAfterRemoval(0, kViewport);
    CHECK_EQ(fixture.layout.scroll(), 0.0);
    CHECK(!fixture.layout.centeredRest());
    CHECK_EQ(fixture.layout.columnX(0, kViewport), rest);
  }
}

// on_overflow centers a column because it and the one it came from cannot share the viewport. A lone column has no such
// pair, so even a fullscreen one is not a centered rest.
UMBRIEL_TEST(onOverflowJudgesNoPairForALoneColumn) {
  Fixture fixture;
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::OnOverflow;
  fixture.addColumns(1);
  fixture.layout.setConstraints([](const View*) { return LayoutConstraints{.fullscreen = true}; });

  fixture.layout.reevaluateColumn(0, kViewport);
  CHECK_EQ(fixture.layout.scroll(), static_cast<double>(fixture.layout.columnX(0, kViewport) + fixture.config.edgePad));
  CHECK(!fixture.layout.centeredRest());
}

// When the last tiled column closes and focus passes to a floating window, no survivor is judged. A later close of an
// unfocused column must not replay that judgment on whatever column is focused by then.
UMBRIEL_TEST(onOverflowForgetsAClosedColumnWithNoTiledSurvivor) {
  Fixture fixture;
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::OnOverflow;
  fixture.layout.insertView(stub(0), 0);
  fixture.layout.activateColumn(0, kViewport);
  fixture.layout.noteRemovalOfFocusedColumn(0);
  fixture.layout.removeView(stub(0));
  fixture.layout.reevaluateAfterRemoval(-1, kViewport);

  for (int column = 0; column < 4; ++column) {
    fixture.layout.insertView(stub(column + 1), column);
  }
  CHECK(fixture.layout.setWidthFromPixels(0, kViewport, 900));
  for (int column = 1; column < 4; ++column) {
    CHECK(fixture.layout.setWidthFromPixels(column, kViewport, 400));
  }
  // 400 + gap + 400 fits, so focusing column 1 from column 2 leaves it uncentered.
  fixture.layout.activateColumn(2, kViewport);
  fixture.layout.activateColumn(1, kViewport);
  const double scroll = fixture.layout.scroll();
  CHECK(!fixture.layout.centeredRest());

  fixture.layout.removeView(stub(4));
  fixture.layout.reevaluateAfterRemoval(fixture.layout.columnOf(stub(2)), kViewport);
  CHECK_EQ(fixture.layout.scroll(), scroll);
  CHECK(!fixture.layout.centeredRest());
}

// A width change has to be judged by the geometry it produced, not by the one the last focus step saw, or the focused
// column stays uncentered until focus happens to leave and come back. Once the pair fits again the centered rest has to
// go with it, which the fit alone would not do: the column is already fully visible.
UMBRIEL_TEST(onOverflowFollowsTheFocusedColumnWidth) {
  Fixture fixture;
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::OnOverflow;
  fixture.addColumns(2);
  // 624 + gap + 624 fills the 1260 viewport exactly, so the pair fits.
  CHECK(fixture.layout.setWidthFromPixels(0, kViewport, 624));
  CHECK(fixture.layout.setWidthFromPixels(1, kViewport, 624));
  fixture.layout.activateColumn(0, kViewport);
  CHECK_EQ(fixture.layout.scroll(), 0.0);

  // 700 + gap + 624 overruns the viewport, so the focused column centers.
  CHECK(fixture.layout.setWidthFromPixels(0, kViewport, 700));
  fixture.layout.reevaluateColumn(0, kViewport);
  CHECK_EQ(fixture.layout.scroll(), -280.0);
  CHECK(fixture.layout.centeredRest());

  // Back to a pair that fits: the column belongs at the edge again.
  CHECK(fixture.layout.setWidthFromPixels(0, kViewport, 624));
  fixture.layout.reevaluateColumn(0, kViewport);
  CHECK_EQ(fixture.layout.scroll(), 0.0);
  CHECK(!fixture.layout.centeredRest());
}

// The last column has no column after it to stand in for a side, so the one before it is measured instead.
UMBRIEL_TEST(onOverflowRecenterAfterTheLastFocusedColumnWidens) {
  Fixture fixture;
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::OnOverflow;
  fixture.addColumns(2);
  CHECK(fixture.layout.setWidthFromPixels(0, kViewport, 624));
  CHECK(fixture.layout.setWidthFromPixels(1, kViewport, 624));
  fixture.layout.activateColumn(1, kViewport);

  CHECK(fixture.layout.setWidthFromPixels(1, kViewport, 700));
  fixture.layout.reevaluateColumn(1, kViewport);

  CHECK_EQ(fixture.layout.scroll(), 356.0);
  CHECK(fixture.layout.centeredRest());
}

// A width change is judged by the pair the focus move was judged by, not by a neighbor picked at resize time: with
// three columns in the way, the pair that overflows is the one focus came from.
UMBRIEL_TEST(onOverflowMeasuresTheSideFocusCameFromAfterAWidthChange) {
  Fixture fixture;
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::OnOverflow;
  fixture.addColumns(3);
  CHECK(fixture.layout.setWidthFromPixels(0, kViewport, 800));
  CHECK(fixture.layout.setWidthFromPixels(1, kViewport, 400));
  CHECK(fixture.layout.setWidthFromPixels(2, kViewport, 500));

  // 800 + gap + 400 fits, so focusing column 1 from column 0 leaves it flush right.
  fixture.layout.activateColumn(0, kViewport);
  fixture.layout.activateColumn(1, kViewport);
  CHECK_EQ(fixture.layout.scroll(), 0.0);

  // 800 + gap + 500 overruns the viewport while the pair with column 2 still fits, so the focused column centers on the
  // side focus came from.
  CHECK(fixture.layout.setWidthFromPixels(1, kViewport, 500));
  fixture.layout.reevaluateColumn(1, kViewport);
  CHECK_EQ(fixture.layout.scroll(), 432.0);
  CHECK(fixture.layout.centeredRest());

  // The side is remembered, so the next change is judged by the same pair rather than by a new one.
  CHECK(fixture.layout.setWidthFromPixels(1, kViewport, 700));
  fixture.layout.reevaluateColumn(1, kViewport);
  CHECK_EQ(fixture.layout.scroll(), 532.0);
  CHECK(fixture.layout.centeredRest());

  // Back to a pair that fits: the two go back side by side at the edge focus came from, where the focus move left them.
  CHECK(fixture.layout.setWidthFromPixels(1, kViewport, 400));
  fixture.layout.reevaluateColumn(1, kViewport);
  CHECK_EQ(fixture.layout.scroll(), 0.0);
  CHECK(!fixture.layout.centeredRest());
}

// A fullscreen lane is wider than the viewport, so it centers; handing the strip back at the restored extent is a width
// change, so the snap judges it too.
UMBRIEL_TEST(onOverflowFollowsAFullscreenTransition) {
  Fixture fixture;
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::OnOverflow;
  fixture.addColumns(3);
  for (int column = 0; column < 3; ++column) {
    CHECK(fixture.layout.setWidthFromPixels(column, kViewport, 700));
  }

  // 700 + gap + 700 overruns the 1260 viewport.
  fixture.layout.activateColumn(0, kViewport);
  fixture.layout.activateColumn(1, kViewport);
  CHECK_EQ(fixture.layout.scroll(), 432.0);

  fixture.enterViewportFill(1, kViewport, fullscreenSecondView);
  CHECK_EQ(fixture.layout.scroll(), static_cast<double>(fixture.layout.columnX(1, kViewport) + fixture.config.edgePad));
  CHECK(fixture.layout.centeredRest());

  // A plain snap would land the column flush against the right edge instead of centering it again.
  fixture.leaveViewportFill(1, kViewport);
  CHECK_EQ(fixture.layout.scroll(), 432.0);
  CHECK(fixture.layout.centeredRest());

  // Scrolling by hand overrides the policy even though the same pair still overflows.
  fixture.layout.setScroll(500.0);
  fixture.enterViewportFill(1, kViewport, fullscreenSecondView);
  fixture.leaveViewportFill(1, kViewport);
  CHECK_EQ(fixture.layout.scroll(), 500.0);
  CHECK(!fixture.layout.centeredRest());
}

UMBRIEL_TEST(onOverflowRestoresAVisibleNeighbor) {
  Fixture fixture;
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::OnOverflow;
  fixture.addColumns(4);
  CHECK(fixture.layout.setWidthFromPixels(0, kViewport, 800));
  CHECK(fixture.layout.setWidthFromPixels(1, kViewport, 600));
  CHECK(fixture.layout.setWidthFromPixels(2, kViewport, 250));
  CHECK(fixture.layout.setWidthFromPixels(3, kViewport, 1150));
  const auto tiled = [](const View* view) { return LayoutConstraints{.minWidth = view == stub(1) ? 600 : 250}; };
  fixture.layout.setConstraints(tiled);

  // Centering the second column reveals the third. Moving focus between them or refocusing either
  // leaves the second column centered.
  fixture.layout.activateColumn(0, kViewport);
  fixture.layout.activateColumn(1, kViewport);
  CHECK(fixture.layout.centeredRest());
  const double before = fixture.layout.scroll();
  for (const int column : {2, 2, 1, 1}) {
    fixture.layout.activateColumn(column, kViewport);
    CHECK_EQ(fixture.layout.scroll(), before);
    CHECK(fixture.toggleMaximize(column, kViewport));
    fixture.layout.arrange(kUsable);
    CHECK(fixture.layout.scroll() != before);
    CHECK(!fixture.toggleMaximize(column, kViewport));
    fixture.layout.arrange(kUsable);
    CHECK_EQ(fixture.layout.scroll(), before);
  }

  // The same pair stops fitting when the output shrinks, so the third column should now be centered.
  fixture.layout.activateColumn(2, kViewport);
  fixture.enterViewportFill(2, kViewport, [](const View* view) {
    return LayoutConstraints{.fullscreen = view == stub(2)};
  });
  fixture.layout.arrange(kUsable);
  constexpr wlr_box smaller{0, 0, 720, 720};
  const int viewport = smaller.width - 2 * fixture.config.edgePad;
  fixture.layout.ensureVisible(2, viewport);
  fixture.layout.arrange(smaller);
  fixture.leaveViewportFill(2, viewport, tiled);
  fixture.layout.arrange(smaller);
  const wlr_box restored = fixture.layout.targetBox(stub(2));
  CHECK_EQ(restored.x, (smaller.width - restored.width) / 2);
}

// Leaving maximize-to-edges makes the pair fit, so the restore is the documented one: the pair side by side at the edge
// focus came from, not at whichever edge the lane left the strip against.
UMBRIEL_TEST(onOverflowPutsThePairBackWhenAMaximizedToEdgesLaneGoesAway) {
  Fixture fixture;
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::OnOverflow;
  // Two 624 wide columns and the gap between them fill the 1260 viewport exactly, so the pair fits.
  fixture.addColumns(3);

  fixture.layout.activateColumn(2, kViewport);
  fixture.layout.activateColumn(1, kViewport);
  CHECK_EQ(fixture.layout.scroll(), 636.0);
  CHECK(!fixture.layout.centeredRest());

  fixture.enterViewportFill(1, kViewport, [](const View* view) {
    return LayoutConstraints{.maximizedToEdges = view == stub(1)};
  });
  CHECK_EQ(fixture.layout.scroll(), static_cast<double>(fixture.layout.columnX(1, kViewport) + fixture.config.edgePad));
  CHECK(fixture.layout.centeredRest());

  // Focus came from the right, so the restored pair fills the viewport.
  fixture.leaveViewportFill(1, kViewport);
  const int scroll = static_cast<int>(std::lround(fixture.layout.scroll()));
  CHECK_EQ(fixture.layout.columnX(1, kViewport) - scroll, 0);
  CHECK_EQ(fixture.layout.columnX(2, kViewport) + fixture.layout.columnWidth(2, kViewport) - scroll, kViewport);
  CHECK(!fixture.layout.centeredRest());
}

// The centering a lane needed was the policy's, so a round trip must not leave it holding one it would take back on the
// next width change and read the user's own column-center as a leftover.
UMBRIEL_TEST(onOverflowLeavesAColumnCenterAloneAfterAFullscreenRoundTrip) {
  Fixture fixture;
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::OnOverflow;
  fixture.addColumns(3);
  CHECK(fixture.layout.setWidthFromPixels(0, kViewport, 400));
  CHECK(fixture.layout.setWidthFromPixels(1, kViewport, 700));
  CHECK(fixture.layout.setWidthFromPixels(2, kViewport, 500));

  fixture.layout.activateColumn(0, kViewport);
  fixture.layout.activateColumn(1, kViewport);
  CHECK_EQ(fixture.layout.scroll(), 0.0);

  fixture.enterViewportFill(1, kViewport, fullscreenSecondView);
  CHECK(fixture.layout.centeredRest());

  fixture.leaveViewportFill(1, kViewport);
  CHECK(!fixture.layout.centeredRest());

  CHECK(fixture.layout.centerColumn(1, kViewport));
  const double centered = fixture.layout.scroll();
  CHECK(centered > 0.0);

  // 500 + gap + 700 still fits, so there is no pair to judge and no centering of the policy's to take back.
  CHECK(fixture.layout.setWidthFromPixels(0, kViewport, 500));
  fixture.layout.reevaluateColumn(1, kViewport);
  CHECK_EQ(fixture.layout.scroll(), centered);
  CHECK(fixture.layout.centeredRest());
}

// A column-center is the user's own, so OnOverflow gives up only the rest it took itself: a width change that keeps the
// pair fitting must leave a manual centering where it is.
UMBRIEL_TEST(onOverflowKeepsAManualCenteredRestAcrossAWidthChange) {
  Fixture fixture;
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::OnOverflow;
  fixture.addColumns(3);
  CHECK(fixture.layout.setWidthFromPixels(0, kViewport, 700));
  CHECK(fixture.layout.setWidthFromPixels(1, kViewport, 300));
  CHECK(fixture.layout.setWidthFromPixels(2, kViewport, 700));

  // 700 + gap + 300 fits, so focusing column 0 from column 1 leaves it flush left.
  fixture.layout.activateColumn(1, kViewport);
  fixture.layout.activateColumn(0, kViewport);
  CHECK_EQ(fixture.layout.scroll(), 0.0);

  CHECK(fixture.layout.centerColumn(0, kViewport));
  const double centered = fixture.layout.scroll();
  CHECK(centered < 0.0);

  // 800 + gap + 300 fits too, so there is no pair to judge and no centering of the policy's to take back.
  CHECK(fixture.layout.setWidthFromPixels(0, kViewport, 800));
  fixture.layout.reevaluateColumn(0, kViewport);
  CHECK_EQ(fixture.layout.scroll(), centered);
  CHECK(fixture.layout.centeredRest());

  // A fullscreen round trip preserves that exact manual rest, even after the column changed width.
  fixture.enterViewportFill(0, kViewport, fullscreenFirstView);
  fixture.layout.arrange(kUsable);
  fixture.leaveViewportFill(0, kViewport);
  CHECK_EQ(fixture.layout.scroll(), centered);
  CHECK(fixture.layout.setWidthFromPixels(0, kViewport, 700));
  fixture.layout.reevaluateColumn(0, kViewport);
  CHECK_EQ(fixture.layout.scroll(), centered);
}

// A rest under Never is the user's own, so a width change must not undo a column-center.
UMBRIEL_TEST(neverKeepsACenteredRestAcrossAWidthChange) {
  Fixture fixture;
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::Never;
  fixture.addColumns(2);
  CHECK(fixture.layout.setWidthFromPixels(0, kViewport, 624));
  CHECK(fixture.layout.setWidthFromPixels(1, kViewport, 624));
  fixture.layout.activateColumn(0, kViewport);
  fixture.layout.centerColumn(0, kViewport);
  const double centered = fixture.layout.scroll();
  CHECK(centered < 0.0);

  CHECK(fixture.layout.setWidthFromPixels(0, kViewport, 700));
  fixture.layout.reevaluateColumn(0, kViewport);

  CHECK_EQ(fixture.layout.scroll(), centered);
  CHECK(fixture.layout.centeredRest());
}

UMBRIEL_TEST(ensureVisibleIsANoOpForAnAlreadyVisibleColumn) {
  Fixture fixture;
  fixture.addColumns(6);
  fixture.layout.setScroll(0);
  fixture.layout.ensureVisible(0, kViewport);
  CHECK_EQ(fixture.layout.scroll(), 0.0);
  CHECK_EQ(fixture.layout.scrollAmountToEnsureVisible(0, kViewport), 0.0);
}

UMBRIEL_TEST(ensureVisibleKeepsAFlushRightColumnInPlace) {
  // Two half-width columns plus a third: the second column is fully visible flush against the viewport edge, so
  // focusing it must not nudge the strip to reveal a sliver of the third column.
  Fixture fixture;
  fixture.addColumns(3);
  fixture.layout.setScroll(0);
  CHECK_EQ(fixture.layout.columnX(1, kViewport) + fixture.layout.columnWidth(1, kViewport), kViewport);
  fixture.layout.ensureVisible(1, kViewport);
  CHECK_EQ(fixture.layout.scroll(), 0.0);
  CHECK_EQ(fixture.layout.scrollAmountToEnsureVisible(1, kViewport), 0.0);
}

UMBRIEL_TEST(ensureVisibleKeepsAFlushLeftColumnInPlace) {
  // Mirrors the flush-right case at the other end: at max scroll the second
  // column sits flush against the left edge, still fully visible.
  Fixture fixture;
  fixture.addColumns(3);
  const double maxScroll = fixture.layout.maxScroll(kViewport);
  fixture.layout.setScroll(maxScroll);
  CHECK_EQ(fixture.layout.columnX(1, kViewport), static_cast<int>(maxScroll));
  fixture.layout.ensureVisible(1, kViewport);
  CHECK_EQ(fixture.layout.scroll(), maxScroll);
  CHECK_EQ(fixture.layout.scrollAmountToEnsureVisible(1, kViewport), 0.0);
}

UMBRIEL_TEST(centerColumnLetsTheFirstColumnRestPastStripStart) {
  Fixture fixture;
  fixture.addColumns(3);
  const double expected = static_cast<double>(fixture.layout.columnX(0, kViewport))
      - (kViewport - fixture.layout.columnWidth(0, kViewport)) / 2.0;

  CHECK(fixture.layout.centerColumn(0, kViewport));
  CHECK(expected < 0.0);
  CHECK_EQ(fixture.layout.scroll(), expected);
  CHECK(fixture.layout.centeredRest());

  fixture.layout.ensureVisible(0, kViewport);
  CHECK_EQ(fixture.layout.scroll(), expected);
  CHECK_EQ(fixture.layout.scrollAmountToEnsureVisible(0, kViewport), 0.0);
}

UMBRIEL_TEST(centerColumnLetsTheLastColumnRestPastStripEnd) {
  Fixture fixture;
  fixture.addColumns(3);
  const double expected = static_cast<double>(fixture.layout.columnX(2, kViewport))
      - (kViewport - fixture.layout.columnWidth(2, kViewport)) / 2.0;

  CHECK(fixture.layout.centerColumn(2, kViewport));
  CHECK(expected > static_cast<double>(fixture.layout.maxScroll(kViewport)));
  CHECK_EQ(fixture.layout.scroll(), expected);
  CHECK(fixture.layout.centeredRest());

  fixture.layout.ensureVisible(2, kViewport);
  CHECK_EQ(fixture.layout.scroll(), expected);
}

UMBRIEL_TEST(rawScrollDoesNotInheritAColumnCenterRest) {
  Fixture fixture;
  fixture.addColumns(3);
  CHECK(fixture.layout.centerColumn(0, kViewport));

  fixture.layout.setScroll(-126.0);
  CHECK(!fixture.layout.centeredRest());
  fixture.layout.ensureVisible(0, kViewport);
  CHECK_EQ(fixture.layout.scroll(), 0.0);
}

UMBRIEL_TEST(revealingAHiddenColumnEndsTheCenteredRest) {
  Fixture fixture;
  fixture.addColumns(3);
  CHECK(fixture.layout.centerColumn(0, kViewport));

  fixture.layout.ensureVisible(2, kViewport);
  CHECK(!fixture.layout.centeredRest());
  CHECK(fixture.layout.scroll() >= 0.0);
  CHECK(fixture.layout.scroll() <= static_cast<double>(fixture.layout.maxScroll(kViewport)));
}

UMBRIEL_TEST(centerColumnRejectsInvalidGeometryWithoutMoving) {
  Fixture fixture;
  fixture.addColumns(2);
  fixture.layout.setScroll(123.0);

  CHECK(!fixture.layout.centerColumn(-1, kViewport));
  CHECK(!fixture.layout.centerColumn(2, kViewport));
  CHECK(!fixture.layout.centerColumn(0, 0));
  CHECK_EQ(fixture.layout.scroll(), 123.0);
  CHECK(!fixture.layout.centeredRest());
}

UMBRIEL_TEST(ensureVisibleGivesBackLeftOverscroll) {
  // Raw gesture overscroll is not a centered resting position. Even though column 0 remains fully visible,
  // ensureVisible must return the strip to its normal range.
  Fixture fixture;
  fixture.addColumns(3);
  const double overscroll = -126.0; // The gesture caps overscroll at 0.1 * viewport.
  fixture.layout.setScroll(overscroll);
  // Pin the path under test: the column is fully visible, so the reveal branch never runs.
  const auto left = static_cast<double>(fixture.layout.columnX(0, kViewport));
  const auto right =
      static_cast<double>(fixture.layout.columnX(0, kViewport) + fixture.layout.columnWidth(0, kViewport) - kViewport);
  CHECK(overscroll <= left);
  CHECK(overscroll >= right);

  fixture.layout.ensureVisible(0, kViewport);
  CHECK_EQ(fixture.layout.scroll(), 0.0);
}

UMBRIEL_TEST(ensureVisibleGivesBackRightOverscroll) {
  // Mirrors the left extremity: raw overscroll past max scroll is still temporary, even while the last column remains
  // fully visible.
  Fixture fixture;
  fixture.addColumns(3);
  const double maxScroll = fixture.layout.maxScroll(kViewport);
  const double overscroll = maxScroll + 126.0;
  fixture.layout.setScroll(overscroll);
  const auto left = static_cast<double>(fixture.layout.columnX(2, kViewport));
  const auto right =
      static_cast<double>(fixture.layout.columnX(2, kViewport) + fixture.layout.columnWidth(2, kViewport) - kViewport);
  CHECK(overscroll <= left);
  CHECK(overscroll >= right);

  fixture.layout.ensureVisible(2, kViewport);
  CHECK_EQ(fixture.layout.scroll(), maxScroll);
}

UMBRIEL_TEST(ensureVisibleAlignsInsertedHalfWidthColumnToTheRightEdge) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.setWidthFraction(0, 1.0));
  CHECK(fixture.layout.setWidthFraction(1, 1.0));

  // A new column opens immediately after the focused left browser, placing it
  // between the two existing full-width columns.
  fixture.layout.insertView(stub(2), 1);
  fixture.layout.ensureVisible(1, kViewport);

  const int rightEdge = fixture.layout.columnX(1, kViewport)
      + fixture.layout.columnWidth(1, kViewport)
      - static_cast<int>(std::lround(fixture.layout.scroll()));
  CHECK_EQ(rightEdge, kViewport);
}

// arrange and targetBox
UMBRIEL_TEST(arrangePlacesColumnsSideBySide) {
  Fixture fixture;
  fixture.addColumns(2);
  fixture.layout.arrange(kUsable);

  const wlr_box first = fixture.layout.targetBox(stub(0));
  const wlr_box second = fixture.layout.targetBox(stub(1));

  CHECK_EQ(first.y, second.y);
  CHECK_EQ(first.height, second.height);
  CHECK_EQ(first.height, kUsable.height - 2 * fixture.config.edgePad);
  CHECK_EQ(second.x, first.x + first.width + fixture.config.totalGap);
  CHECK_EQ(first.x, kUsable.x + fixture.config.edgePad);
}

UMBRIEL_TEST(arrangeStacksRowsWithinAColumn) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.consume(stub(1), -1));
  fixture.layout.arrange(kUsable);

  const wlr_box upper = fixture.layout.targetBox(stub(0));
  const wlr_box lower = fixture.layout.targetBox(stub(1));

  CHECK_EQ(upper.x, lower.x);
  CHECK_EQ(upper.width, lower.width);
  CHECK_EQ(lower.y, upper.y + upper.height + fixture.config.totalGap);
  // Equal weights split the stack evenly, within rounding.
  CHECK_NEAR(upper.height, lower.height, 1);
}

UMBRIEL_TEST(arrangeHonorsClientMinHeight) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.consume(stub(1), -1));
  fixture.layout.setConstraints([](const View*) { return LayoutConstraints{.minHeight = 600}; });
  fixture.layout.arrange(kUsable);

  CHECK(fixture.layout.targetBox(stub(0)).height >= 600);
  CHECK(fixture.layout.targetBox(stub(1)).height >= 600);
}

UMBRIEL_TEST(rowsJoiningAFullHeightRowFitTheColumn) {
  Fixture fixture;
  fixture.addColumns(5);
  fixture.layout.setConstraints([](const View*) { return LayoutConstraints{.minHeight = 120}; });
  CHECK(fixture.layout.consume(stub(1), -1));
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.setHeightFraction(stub(0), 1.0));
  for (int id = 2; id < 5; ++id) {
    CHECK(fixture.layout.consume(stub(id), -1));
    fixture.layout.arrange(kUsable);
  }

  for (int id = 0; id < 5; ++id) {
    const wlr_box box = fixture.layout.targetBox(stub(id));
    CHECK(box.height >= 120);
    CHECK(box.y + box.height <= kUsable.height - fixture.config.edgePad);
  }
}

UMBRIEL_TEST(aRowAtItsMinimumDoesNotStopAnotherFromGrowing) {
  Fixture fixture;
  fixture.addColumns(3);
  fixture.layout.setConstraints([](const View*) { return LayoutConstraints{.minHeight = 100}; });
  CHECK(fixture.layout.consume(stub(1), -1));
  CHECK(fixture.layout.consume(stub(2), -1));
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.setHeightFraction(stub(0), 0.0));
  fixture.layout.arrange(kUsable);
  const int topHeight = fixture.layout.targetBox(stub(0)).height;
  const int bottomHeight = fixture.layout.targetBox(stub(2)).height;

  CHECK(fixture.layout.setHeightFraction(stub(2), fixture.layout.heightFraction(stub(2)) + 0.1));
  fixture.layout.arrange(kUsable);

  CHECK_EQ(topHeight, 100);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).height, topHeight);
  CHECK(fixture.layout.targetBox(stub(2)).height > bottomHeight);
}

UMBRIEL_TEST(theLastRowTakesTheSpaceACappedRowLeaves) {
  Fixture fixture;
  fixture.addColumns(3);
  fixture.layout.setConstraints([](const View* view) {
    return LayoutConstraints{.maxHeight = view == stub(1) ? 100 : 0};
  });
  CHECK(fixture.layout.consume(stub(1), -1));
  CHECK(fixture.layout.consume(stub(2), -1));
  fixture.layout.arrange(kUsable);

  const wlr_box last = fixture.layout.targetBox(stub(2));
  CHECK_EQ(fixture.layout.targetBox(stub(1)).height, 100);
  CHECK_EQ(last.y + last.height, kUsable.height - fixture.config.edgePad);
}

UMBRIEL_TEST(targetBoxOfAnUnknownViewIsEmpty) {
  Fixture fixture;
  fixture.addColumns(1);
  fixture.layout.arrange(kUsable);
  const wlr_box box = fixture.layout.targetBox(stub(99));
  CHECK_EQ(box.width, 0);
  CHECK_EQ(box.height, 0);
}

UMBRIEL_TEST(arrangeShiftsColumnsByTheScrollOffset) {
  Fixture fixture;
  fixture.addColumns(6);
  fixture.layout.arrange(kUsable);
  const int unscrolled = fixture.layout.targetBox(stub(0)).x;

  fixture.layout.setScroll(100);
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).x, unscrolled - 100);
}

UMBRIEL_TEST(arrangeOnAnEmptyLayoutIsHarmless) {
  Fixture fixture;
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.columns().size(), size_t{0});
  CHECK_EQ(fixture.layout.maxScroll(kViewport), 0);
}

// row weights
UMBRIEL_TEST(heightWeightsDefaultToOneAndTrackViews) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.consume(stub(1), -1));
  CHECK_NEAR(fixture.layout.heightWeight(0, 0), 1.0, 1e-9);
  CHECK_NEAR(fixture.layout.heightWeight(0, 1), 1.0, 1e-9);
  CHECK_EQ(fixture.layout.columns()[0].heightWeights.size(), size_t{2});
}

UMBRIEL_TEST(setHeightWeightChangesTheStackSplit) {
  Fixture fixture;
  fixture.addColumns(2);
  CHECK(fixture.layout.consume(stub(1), -1));
  CHECK(fixture.layout.setHeightWeight(0, 0, 3.0));
  fixture.layout.arrange(kUsable);

  const wlr_box upper = fixture.layout.targetBox(stub(0));
  const wlr_box lower = fixture.layout.targetBox(stub(1));
  CHECK(upper.height > lower.height);
}

UMBRIEL_TEST(gapWeightsInsetTheStack) {
  Fixture fixture;
  fixture.addColumns(1);
  fixture.layout.arrange(kUsable);
  const int fullHeight = fixture.layout.targetBox(stub(0)).height;

  CHECK(fixture.layout.setTopGapWeight(0, 1.0));
  fixture.layout.arrange(kUsable);
  const wlr_box inset = fixture.layout.targetBox(stub(0));
  CHECK(inset.height < fullHeight);
  CHECK(inset.y > kUsable.y + fixture.config.edgePad);
  CHECK_NEAR(fixture.layout.topGapWeight(0), 1.0, 1e-9);
}

UMBRIEL_TEST(insertAtBottomConsumesTheResizedGap) {
  Fixture fixture;
  fixture.addColumns(1);
  CHECK(fixture.layout.setHeightWeight(0, 0, 0.25));
  CHECK(fixture.layout.setBottomGapWeight(0, 0.75));
  fixture.layout.arrange(kUsable);
  const wlr_box upperBefore = fixture.layout.targetBox(stub(0));

  fixture.layout.insertViewIntoColumn(stub(1), 0, 1);
  fixture.layout.arrange(kUsable);

  const wlr_box upperAfter = fixture.layout.targetBox(stub(0));
  const wlr_box lower = fixture.layout.targetBox(stub(1));
  CHECK_EQ(upperAfter.height, upperBefore.height);
  CHECK_EQ(lower.y, upperAfter.y + upperAfter.height + fixture.config.totalGap);
  CHECK_EQ(lower.y + lower.height, kUsable.y + kUsable.height - fixture.config.edgePad);
  CHECK_NEAR(fixture.layout.bottomGapWeight(0), 0.0, 1e-9);
}

UMBRIEL_TEST(insertAtTopConsumesTheResizedGap) {
  Fixture fixture;
  fixture.addColumns(1);
  CHECK(fixture.layout.setHeightWeight(0, 0, 0.25));
  CHECK(fixture.layout.setTopGapWeight(0, 0.75));
  fixture.layout.arrange(kUsable);
  const wlr_box lowerBefore = fixture.layout.targetBox(stub(0));

  fixture.layout.insertViewIntoColumn(stub(1), 0, 0);
  fixture.layout.arrange(kUsable);

  const wlr_box upper = fixture.layout.targetBox(stub(1));
  const wlr_box lowerAfter = fixture.layout.targetBox(stub(0));
  CHECK_EQ(lowerAfter.height, lowerBefore.height);
  CHECK_EQ(upper.y, kUsable.y + fixture.config.edgePad);
  CHECK_EQ(lowerAfter.y, upper.y + upper.height + fixture.config.totalGap);
  CHECK_NEAR(fixture.layout.topGapWeight(0), 0.0, 1e-9);
}

// vertical scrolling
UMBRIEL_TEST(verticalArrangePlacesLanesTopToBottom) {
  Fixture fixture(ScrollingDirection::Vertical);
  fixture.addColumns(2);
  fixture.layout.arrange(kUsable);

  const wlr_box first = fixture.layout.targetBox(stub(0));
  const wlr_box second = fixture.layout.targetBox(stub(1));
  CHECK_EQ(first.x, 10);
  CHECK_EQ(first.y, 10);
  CHECK_EQ(first.width, 1260);
  CHECK_EQ(first.height, 344);
  CHECK_EQ(second.x, 10);
  CHECK_EQ(second.y, 366);
  CHECK_EQ(second.width, 1260);
  CHECK_EQ(second.height, 344);
}

UMBRIEL_TEST(verticalArrangeStacksViewsSideBySideWithinALane) {
  Fixture fixture(ScrollingDirection::Vertical);
  fixture.addColumns(2);
  CHECK(fixture.layout.consume(stub(1), -1));
  fixture.layout.arrange(kUsable);

  const wlr_box left = fixture.layout.targetBox(stub(0));
  const wlr_box right = fixture.layout.targetBox(stub(1));
  CHECK_EQ(left.y, right.y);
  CHECK_EQ(left.height, right.height);
  CHECK_EQ(right.x, left.x + left.width + fixture.config.totalGap);
  CHECK_NEAR(left.width, right.width, 1);
  CHECK_EQ(left.height, 344);
}

UMBRIEL_TEST(verticalLaneExtentUsesTheGapAwareFormula) {
  Fixture fixture(ScrollingDirection::Vertical);
  fixture.addColumns(1);
  CHECK_EQ(fixture.layout.columnWidth(0, kVerticalViewport), 344);
}

UMBRIEL_TEST(verticalInitialSizeMatchesWhatArrangeWillAssign) {
  Fixture fixture(ScrollingDirection::Vertical);
  const Layout::InitialSize initial = fixture.layout.initialSize(kUsable, false, std::nullopt, std::nullopt, nullptr);
  CHECK_EQ(initial.width, 1260);
  CHECK_EQ(initial.height, 344);

  fixture.addColumns(1);
  fixture.layout.arrange(kUsable);
  const wlr_box arranged = fixture.layout.targetBox(stub(0));
  CHECK_EQ(initial.width, arranged.width);
  CHECK_EQ(initial.height, arranged.height);
}

UMBRIEL_TEST(clientMinHeightWidensAVerticalLane) {
  Fixture fixture(ScrollingDirection::Vertical);
  fixture.addColumns(1);
  const int unconstrained = fixture.layout.columnWidth(0, kVerticalViewport);
  fixture.layout.setConstraints([](const View*) { return LayoutConstraints{.minHeight = 500}; });
  CHECK(fixture.layout.columnWidth(0, kVerticalViewport) > unconstrained);
  CHECK_EQ(fixture.layout.columnWidth(0, kVerticalViewport), 500);
}

UMBRIEL_TEST(clientMaxHeightNarrowsAVerticalLane) {
  Fixture fixture(ScrollingDirection::Vertical);
  fixture.addColumns(1);
  fixture.layout.setConstraints([](const View*) { return LayoutConstraints{.maxHeight = 300}; });
  CHECK_EQ(fixture.layout.columnWidth(0, kVerticalViewport), 300);
}

UMBRIEL_TEST(clientMinWidthClampsWithinAVerticalLane) {
  Fixture fixture(ScrollingDirection::Vertical);
  fixture.addColumns(2);
  CHECK(fixture.layout.consume(stub(1), -1));
  fixture.layout.setConstraints([](const View*) { return LayoutConstraints{.minWidth = 900}; });
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.targetBox(stub(0)).width >= 900);
  CHECK(fixture.layout.targetBox(stub(1)).width >= 900);
}

UMBRIEL_TEST(verticalArrangeShiftsLanesByTheScrollOffset) {
  Fixture fixture(ScrollingDirection::Vertical);
  fixture.addColumns(3);
  fixture.layout.arrange(kUsable);
  const wlr_box unscrolled = fixture.layout.targetBox(stub(0));

  fixture.layout.setScroll(100);
  fixture.layout.arrange(kUsable);
  const wlr_box scrolled = fixture.layout.targetBox(stub(0));
  CHECK_EQ(scrolled.x, unscrolled.x);
  CHECK_EQ(scrolled.y, unscrolled.y - 100);
}

UMBRIEL_TEST(verticalResizeBottomEdgeGrowsTheLaneWithDy) {
  Fixture fixture(ScrollingDirection::Vertical);
  fixture.addColumns(1);
  fixture.layout.arrange(kUsable);
  const int before = fixture.layout.targetBox(stub(0)).height;

  auto resize = fixture.layout.beginResize(stub(0), WLR_EDGE_BOTTOM, kUsable);
  CHECK(resize != nullptr);
  resize->applyDelta(0.0, 40.0, kUsable);
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.targetBox(stub(0)).height > before);
}

UMBRIEL_TEST(directionFlipKeepsFractionsAndRearranges) {
  Fixture fixture;
  fixture.addColumns(2);
  const double firstFraction = fixture.layout.widthFraction(0);
  const double secondFraction = fixture.layout.widthFraction(1);
  fixture.layout.arrange(kUsable);
  const wlr_box horizontal = fixture.layout.targetBox(stub(0));

  fixture.config.scrolling.direction = ScrollingDirection::Vertical;
  fixture.layout.setConfig(&fixture.config);
  fixture.layout.arrange(kUsable);
  const wlr_box vertical = fixture.layout.targetBox(stub(0));

  CHECK_NEAR(fixture.layout.widthFraction(0), firstFraction, 1e-9);
  CHECK_NEAR(fixture.layout.widthFraction(1), secondFraction, 1e-9);
  CHECK_EQ(horizontal.width, 624);
  CHECK_EQ(horizontal.height, 700);
  CHECK_EQ(vertical.width, 1260);
  CHECK_EQ(vertical.height, 344);
}

UMBRIEL_TEST(snapshotRestoresColumnsStacksWidthsAndViewport) {
  Fixture source;
  source.addColumns(4);
  CHECK(source.layout.consume(stub(2), -1));
  CHECK(source.layout.moveViewVertical(stub(2), -1));
  source.layout.moveColumn(2, 0);

  const int resized = source.layout.columnOf(stub(0));
  const int stacked = source.layout.columnOf(stub(2));
  CHECK(source.layout.setWidthFraction(resized, 0.67));
  CHECK(source.layout.toggleFullWidth(resized));
  CHECK(source.layout.setHeightWeight(stacked, 0, 2.5));
  CHECK(source.layout.setTopGapWeight(stacked, 0.25));
  CHECK(source.layout.setBottomGapWeight(stacked, 0.75));
  source.layout.setScroll(137.0, true);
  source.layout.arrange(kUsable);

  const auto capture = source.layout.captureState();
  Fixture restored;
  CHECK(restored.layout.restoreState(*capture.snapshot, capture.members));
  restored.layout.setScroll(0.0);
  restored.layout.restoreSnapshotViewport(*capture.snapshot, kViewport, true);
  restored.layout.arrange(kUsable);

  CHECK_EQ(restored.layout.columns().size(), source.layout.columns().size());
  for (size_t column = 0; column < source.layout.columns().size(); ++column) {
    const Column& expected = source.layout.columns()[column];
    const Column& actual = restored.layout.columns()[column];
    CHECK_EQ(actual.views, expected.views);
    CHECK_EQ(actual.heightWeights, expected.heightWeights);
    CHECK_EQ(actual.topGapWeight, expected.topGapWeight);
    CHECK_EQ(actual.bottomGapWeight, expected.bottomGapWeight);
    CHECK_EQ(actual.widthFrac, expected.widthFrac);
    CHECK_EQ(actual.savedWidthFrac, expected.savedWidthFrac);
    CHECK_EQ(actual.rememberedScrollingExtents, expected.rememberedScrollingExtents);
  }
  CHECK_EQ(restored.layout.scroll(), source.layout.scroll());
  CHECK_EQ(restored.layout.centeredRest(), source.layout.centeredRest());
  for (int id = 0; id < 4; ++id) {
    const wlr_box expected = source.layout.targetBox(stub(id));
    const wlr_box actual = restored.layout.targetBox(stub(id));
    CHECK_EQ(actual.x, expected.x);
    CHECK_EQ(actual.y, expected.y);
    CHECK_EQ(actual.width, expected.width);
    CHECK_EQ(actual.height, expected.height);
  }

  CHECK(!restored.layout.toggleFullWidth(restored.layout.columnOf(stub(0))));
  CHECK_NEAR(restored.layout.widthFraction(restored.layout.columnOf(stub(0))), 0.67, 1e-9);
}

UMBRIEL_TEST(snapshotKeepsRememberedExtents) {
  Fixture source;
  source.addColumns(2);
  CHECK(source.layout.setWidthFraction(0, 1.0 / 3));
  CHECK(source.layout.setWidthFraction(1, 2.0 / 3));
  CHECK(source.layout.consumeFrom(stub(0), 1));
  const auto capture = source.layout.captureState();

  Fixture restored;
  CHECK(restored.layout.restoreState(*capture.snapshot, capture.members));
  CHECK_EQ(
      restored.layout.columns()[0].rememberedScrollingExtents, source.layout.columns()[0].rememberedScrollingExtents
  );
  CHECK(restored.layout.expel(stub(1), 1));
  CHECK_EQ(restored.layout.columns()[0].widthFrac, 1.0 / 3);
  CHECK_EQ(restored.layout.columns()[1].widthFrac, 2.0 / 3);
}

UMBRIEL_TEST(snapshotPrunesMissingRowsAndColumns) {
  Fixture source;
  source.addColumns(3);
  CHECK(source.layout.consume(stub(1), -1));
  source.layout.arrange(kUsable);
  source.layout.setScroll(636.0);
  const auto capture = source.layout.captureState();
  auto survivors = capture.members;
  std::erase_if(survivors, [](const auto& member) { return member.view == stub(1) || member.view == stub(2); });

  Fixture restored;
  CHECK(restored.layout.restoreState(*capture.snapshot, survivors));
  restored.layout.restoreSnapshotViewport(*capture.snapshot, kViewport, true);
  restored.layout.arrange(kUsable);
  CHECK_EQ(restored.layout.columns().size(), size_t{1});
  CHECK_EQ(restored.layout.columns()[0].views.size(), size_t{1});
  CHECK_EQ(restored.layout.columns()[0].views[0], stub(0));
  CHECK_EQ(restored.layout.scroll(), 0.0);
  const wlr_box survivor = restored.layout.targetBox(stub(0));
  CHECK(survivor.x < kUsable.x + kUsable.width);
  CHECK(survivor.x + survivor.width > kUsable.x);
}

UMBRIEL_TEST(snapshotKeepsTheAnchorAtTheSameRelativePositionOnANewViewport) {
  Fixture source;
  source.addColumns(4);
  source.layout.arrange(kUsable);
  source.layout.setScroll(500.0);
  source.layout.arrange(kUsable);
  const int anchor = 1;
  const double expectedFraction = (source.layout.columnX(anchor, kViewport)
                                   + source.layout.columnWidth(anchor, kViewport) / 2.0
                                   - source.layout.scroll())
      / kViewport;

  const auto capture = source.layout.captureState();
  Fixture restored;
  CHECK(restored.layout.restoreState(*capture.snapshot, capture.members));
  constexpr int newViewport = 800;
  constexpr wlr_box newUsable{0, 0, newViewport + 20, 720};
  restored.layout.restoreSnapshotViewport(*capture.snapshot, newViewport, false);
  restored.layout.arrange(newUsable);

  const double anchorCenter =
      restored.layout.columnX(anchor, newViewport) + restored.layout.columnWidth(anchor, newViewport) / 2.0;
  CHECK_EQ(restored.layout.scroll(), std::round(anchorCenter - expectedFraction * newViewport));
  CHECK(restored.layout.scroll() >= 0.0);
  CHECK(restored.layout.scroll() <= restored.layout.maxScroll(newViewport));
}

UMBRIEL_TEST(snapshotFallsBackToTheNearestLaneWhenTheCenteredLaneClosed) {
  Fixture source;
  source.addColumns(5);
  source.layout.arrange(kUsable);
  source.layout.setScroll(954.0);
  source.layout.arrange(kUsable);
  const double expectedFraction =
      (source.layout.columnX(1, kViewport) + source.layout.columnWidth(1, kViewport) / 2.0 - source.layout.scroll())
      / kViewport;

  const auto capture = source.layout.captureState();
  auto survivors = capture.members;
  std::erase_if(survivors, [](const auto& member) { return member.view == stub(2); });
  Fixture restored;
  CHECK(restored.layout.restoreState(*capture.snapshot, survivors));
  restored.layout.restoreSnapshotViewport(*capture.snapshot, kViewport, true);
  restored.layout.arrange(kUsable);

  const int anchor = restored.layout.columnOf(stub(1));
  const double actualFraction = (restored.layout.columnX(anchor, kViewport)
                                 + restored.layout.columnWidth(anchor, kViewport) / 2.0
                                 - restored.layout.scroll())
      / kViewport;
  CHECK_NEAR(actualFraction, expectedFraction, 1e-9);
  CHECK(restored.layout.scroll() > 0.0);
  CHECK(restored.layout.scroll() < restored.layout.maxScroll(kViewport));
}

UMBRIEL_TEST(snapshotRejectsRawScrollWhenLaneGeometryChanged) {
  Fixture source;
  source.addColumns(4);
  source.layout.arrange(kUsable);
  source.layout.setScroll(500.0);
  source.layout.arrange(kUsable);
  const double expectedFraction =
      (source.layout.columnX(1, kViewport) + source.layout.columnWidth(1, kViewport) / 2.0 - source.layout.scroll())
      / kViewport;

  const auto capture = source.layout.captureState();
  Fixture restored;
  CHECK(restored.layout.restoreState(*capture.snapshot, capture.members));
  CHECK(restored.layout.setWidthFraction(0, 0.70));
  restored.layout.restoreSnapshotViewport(*capture.snapshot, kViewport, true);
  restored.layout.arrange(kUsable);

  const int anchor = restored.layout.columnOf(stub(1));
  const double actualFraction = (restored.layout.columnX(anchor, kViewport)
                                 + restored.layout.columnWidth(anchor, kViewport) / 2.0
                                 - restored.layout.scroll())
      / kViewport;
  CHECK_NEAR(actualFraction, expectedFraction, 1e-9);
  CHECK(restored.layout.scroll() != source.layout.scroll());
}

UMBRIEL_TEST(snapshotUsesMemberIdsInsteadOfCapturedViewPointers) {
  Fixture source;
  source.addColumns(3);
  CHECK(source.layout.consume(stub(2), -1));
  const auto capture = source.layout.captureState();
  auto remapped = capture.members;
  for (auto& member : remapped) {
    member.view = stub(10 + static_cast<int>(member.id));
  }
  std::ranges::reverse(remapped);

  Fixture restored;
  CHECK(restored.layout.restoreState(*capture.snapshot, remapped));
  CHECK_EQ(restored.layout.columns().size(), size_t{2});
  CHECK_EQ(restored.layout.columns()[0].views[0], stub(10));
  CHECK_EQ(restored.layout.columns()[1].views[0], stub(11));
  CHECK_EQ(restored.layout.columns()[1].views[1], stub(12));
}

// wide columns: a scrolling column may span more than one viewport, panned through with scroll actions.
UMBRIEL_TEST(wideFractionSpansMultipleViewports) {
  Fixture fixture;
  fixture.addColumns(1);
  // Slot arithmetic: round(fraction * (viewport + totalGap)) - totalGap.
  CHECK(fixture.layout.setWidthFraction(0, 2.0));
  CHECK(fixture.layout.widthFraction(0) == 2.0);
  CHECK_EQ(fixture.layout.columnWidth(0, kViewport), 2532);

  // The wide ceiling is 4.0; the floor stays 0.1.
  CHECK(fixture.layout.setWidthFraction(0, 5.0));
  CHECK(fixture.layout.widthFraction(0) == 4.0);
  CHECK(fixture.layout.setWidthFraction(0, 0.0));
  CHECK(fixture.layout.widthFraction(0) == 0.1);
}

UMBRIEL_TEST(wideLoneColumnScrollsAndSnapsAtBothEnds) {
  Fixture fixture;
  fixture.addColumns(1);
  CHECK(fixture.layout.setWidthFraction(0, 2.0));
  const int width = fixture.layout.columnWidth(0, kViewport);
  CHECK_EQ(width, 2532);
  CHECK_EQ(fixture.layout.maxScroll(kViewport), width - kViewport);

  // A wide column has two real rest points: flush with each viewport edge.
  const auto snap = fixture.layout.snapScrolls(0, kViewport);
  CHECK(snap[0] != snap[1]);
  CHECK(snap[0] == fixture.layout.columnX(0, kViewport));
  CHECK(snap[1] == fixture.layout.columnX(0, kViewport) + width - kViewport);

  // A viewport-wide column still rests at the single covering offset.
  Fixture full;
  full.addColumns(1);
  CHECK(full.layout.setWidthFraction(0, 1.0));
  const auto cover = full.layout.snapScrolls(0, kViewport);
  CHECK(cover[0] == cover[1]);
}

UMBRIEL_TEST(ensureVisibleKeepsAPannedWideColumn) {
  Fixture fixture;
  fixture.addColumns(1);
  CHECK(fixture.layout.setWidthFraction(0, 2.0));
  const int width = fixture.layout.columnWidth(0, kViewport);
  const int x = fixture.layout.columnX(0, kViewport);

  // Already inside the pan range: refocusing must not yank the strip away from where the user panned.
  fixture.layout.setScroll(x + 600.0);
  fixture.layout.ensureVisible(0, kViewport);
  CHECK(fixture.layout.scroll() == x + 600.0);

  fixture.enterViewportFill(0, kViewport, fullscreenFirstView);
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).width, kUsable.width);
  fixture.leaveViewportFill(0, kViewport);
  CHECK_EQ(fixture.layout.scroll(), x + 600.0);

  // Past the trailing edge: clamped to right-flush.
  fixture.layout.setScroll(x + width);
  fixture.layout.ensureVisible(0, kViewport);
  CHECK(fixture.layout.scroll() == x + width - kViewport);
}

UMBRIEL_TEST(wideColumnKeepsItsPanWhenCenteringChangesDuringMaximize) {
  Fixture fixture;
  fixture.addColumns(1);
  CHECK(fixture.layout.setWidthFraction(0, 2.0));
  fixture.layout.setScroll(240.0);
  CHECK(fixture.toggleMaximize(0, kViewport));
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::Always;
  fixture.layout.reconcileFocusedColumn(0, kViewport);
  fixture.layout.arrange(kUsable);
  CHECK(!fixture.toggleMaximize(0, kViewport));
  CHECK_EQ(fixture.layout.scroll(), 240.0);
}

UMBRIEL_TEST(activateColumnPansAWideColumnFromTheEntrySide) {
  Fixture fixture;
  fixture.addColumns(3);
  CHECK(fixture.layout.setWidthFraction(1, 2.0));
  const int x = fixture.layout.columnX(1, kViewport);
  const int width = fixture.layout.columnWidth(1, kViewport);

  // Focus arriving from the right neighbor lands the trailing edge...
  fixture.layout.setScroll(0.0);
  fixture.layout.activateColumn(1, kViewport, 2);
  CHECK(fixture.layout.scroll() == x + width - kViewport);

  // ...and from the left neighbor, the leading edge. Parked past the trailing edge first, where the clamp fallback
  // would give trailing: only the entry-side rule lands leading here.
  fixture.layout.setScroll(x + width);
  fixture.layout.activateColumn(1, kViewport, 0);
  CHECK(fixture.layout.scroll() == x);
}

UMBRIEL_TEST(alwaysPolicyDoesNotRecenterAPannableColumn) {
  // A column wider than the viewport pans, so Always centering must not yank the strip to its midpoint on refocus.
  Fixture fixture;
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::Always;
  fixture.addColumns(1);
  CHECK(fixture.layout.setWidthFraction(0, 2.0));
  const int x = fixture.layout.columnX(0, kViewport);

  fixture.layout.setScroll(x + 600.0);
  fixture.layout.ensureVisible(0, kViewport);
  CHECK(fixture.layout.scroll() == x + 600.0);
}

UMBRIEL_TEST(snapVisibleKeepsAnEntrySideLanding) {
  // A forced snap (a fullscreen or maximize-to-edges extent change) must not overwrite the edge the focus move landed:
  // the pan rule owns the strip even when the snap forces.
  Fixture fixture;
  fixture.addColumns(3);
  CHECK(fixture.layout.setWidthFraction(1, 2.0));
  const int x = fixture.layout.columnX(1, kViewport);
  const int width = fixture.layout.columnWidth(1, kViewport);

  fixture.layout.setScroll(0.0);
  fixture.layout.activateColumn(1, kViewport, 2);
  CHECK(fixture.layout.scroll() == x + width - kViewport);

  fixture.layout.snapVisible(1, kViewport);
  CHECK(fixture.layout.scroll() == x + width - kViewport);
}

UMBRIEL_TEST(widthGrowthKeepsTheLeadingEdge) {
  // Never policy: growing a focused column past the viewport anchors its leading edge instead of recentring.
  Fixture fixture;
  fixture.addColumns(3);
  CHECK(fixture.layout.setWidthFraction(1, 1.0));
  fixture.layout.activateColumn(1, kViewport, 0);
  const auto x = static_cast<double>(fixture.layout.columnX(1, kViewport));
  CHECK(fixture.layout.scroll() == x);
  CHECK(fixture.layout.setWidthFraction(1, 2.0));
  fixture.layout.reevaluateColumn(1, kViewport);
  CHECK(fixture.layout.scroll() == x);
}

UMBRIEL_TEST(wideningAPolicyCenteredColumnFollowsThePanRule) {
  // OnOverflow centered this column because its pair overflowed. Widening it past the viewport must not "undo" that
  // centering to the neighbor's edge: the pan rule owns the strip and lands the nearest edge of the pan range.
  Fixture fixture;
  fixture.config.scrolling.centerFocused = CenterFocusedColumn::OnOverflow;
  fixture.addColumns(2);
  CHECK(fixture.layout.setWidthFraction(0, 0.9));
  CHECK(fixture.layout.setWidthFraction(1, 0.9));
  fixture.layout.activateColumn(1, kViewport, 0);
  CHECK(fixture.layout.setWidthFraction(1, 2.0));
  fixture.layout.reevaluateColumn(1, kViewport);
  const auto leading = static_cast<double>(fixture.layout.columnX(1, kViewport));
  CHECK(fixture.layout.scroll() == leading);
}

UMBRIEL_TEST(justOverTheViewportStillPans) {
  // Between one viewport and the fullscreen overhang lies a band of user-set fractions; those columns pan too.
  Fixture fixture;
  fixture.addColumns(1);
  CHECK(fixture.layout.setWidthFraction(0, 1.01));
  CHECK_EQ(fixture.layout.columnWidth(0, kViewport), 1273);
  const auto snap = fixture.layout.snapScrolls(0, kViewport);
  CHECK(snap[0] != snap[1]);
}

UMBRIEL_TEST(snapshotRoundTripKeepsWideFractions) {
  Fixture source;
  source.addColumns(1);
  CHECK(source.layout.setWidthFraction(0, 1.5));
  const auto capture = source.layout.captureState();

  Fixture restored;
  CHECK(restored.layout.restoreState(*capture.snapshot, capture.members));
  CHECK(restored.layout.widthFraction(0) == 1.5);
}

int main() { return RUN_TESTS(); }
