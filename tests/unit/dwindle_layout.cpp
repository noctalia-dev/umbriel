#include "check.h"
#include "config/config.h"
#include "layout/dwindle.h"

// clang-format off
// See keybind_parse.cpp: <cmath> must precede the wayland chain.
#include <cmath>
#include <algorithm>
#include <optional>
extern "C" {
#include <wlr/util/box.h>
#include <wlr/util/edges.h>
}
// clang-format on

using umbriel::DwindleLayout;
using umbriel::Layout;
using umbriel::LayoutConstraints;
using umbriel::ResolvedLayoutConfig;
using umbriel::View;

namespace {

  // The layout treats View as an opaque identity; these are addresses, never
  // dereferenced.
  View* stub(int id) { return reinterpret_cast<View*>(static_cast<uintptr_t>(0x2000 + (id * 0x10))); }

  ResolvedLayoutConfig dwindleConfig() {
    ResolvedLayoutConfig config;
    config.mode = umbriel::LayoutMode::Dwindle;
    config.gap = 8;
    config.totalGap = 12;
    config.edgePad = 10;
    return config;
  }

  constexpr wlr_box kUsable{0, 0, 1280, 720};
  constexpr wlr_box kPortraitUsable{0, 0, 1080, 1920};

  struct Fixture {
    ResolvedLayoutConfig config = dwindleConfig();
    DwindleLayout layout;

    Fixture() { layout.setConfig(&config); }

    // Deliberately no arrange() between inserts: Workspace::applyConfig
    // batch-inserts on a fresh layout when the layout mode changes.
    void addLeaves(int count) {
      for (int i = 0; i < count; ++i) {
        layout.insertView(stub(i), i);
      }
    }
  };

  bool overlaps(const wlr_box& a, const wlr_box& b) {
    return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
  }

} // namespace

// tree bookkeeping
UMBRIEL_TEST(firstLeafFillsTheUsableArea) {
  Fixture fixture;
  fixture.addLeaves(1);
  fixture.layout.arrange(kUsable);

  const wlr_box box = fixture.layout.targetBox(stub(0));
  CHECK_EQ(box.x, kUsable.x + fixture.config.edgePad);
  CHECK_EQ(box.y, kUsable.y + fixture.config.edgePad);
  CHECK_EQ(box.width, kUsable.width - 2 * fixture.config.edgePad);
  CHECK_EQ(box.height, kUsable.height - 2 * fixture.config.edgePad);
}

UMBRIEL_TEST(insertBuildsOneLeafPerView) {
  Fixture fixture;
  fixture.addLeaves(4);
  CHECK_EQ(fixture.layout.columns().size(), size_t{4});
  for (int i = 0; i < 4; ++i) {
    CHECK(fixture.layout.columnOf(stub(i)) >= 0);
  }
}

UMBRIEL_TEST(insertIsIdempotentPerView) {
  Fixture fixture;
  fixture.addLeaves(1);
  fixture.layout.insertView(stub(0), 0);
  CHECK_EQ(fixture.layout.columns().size(), size_t{1});
}

UMBRIEL_TEST(batchInsertWithoutArrangeKeepsEveryView) {
  // Workspace::applyConfig creates a fresh layout and re-inserts every tiled view in a loop, arranging only afterwards.
  // insertView locates its target leaf through the flat-column cache, so if a structural edit leaves that cache stale,
  // every view after the first is silently dropped.
  Fixture fixture;
  for (int i = 0; i < 5; ++i) {
    fixture.layout.insertView(stub(i), static_cast<int>(fixture.layout.columns().size()));
  }
  CHECK_EQ(fixture.layout.columns().size(), size_t{5});

  fixture.layout.arrange(kUsable);
  for (int i = 0; i < 5; ++i) {
    CHECK(fixture.layout.columnOf(stub(i)) >= 0);
    CHECK(fixture.layout.targetBox(stub(i)).width > 0);
  }
}

UMBRIEL_TEST(swapOperationsRefreshTheColumnMapping) {
  // Horizontal consume, expel, vertical movement, and column movement reassign leaf views. The column mapping must be
  // current straight afterwards, without waiting for the next arrange().
  Fixture fixture;
  fixture.addLeaves(2);
  const int first = fixture.layout.columnOf(stub(0));
  const int second = fixture.layout.columnOf(stub(1));
  CHECK(first >= 0);
  CHECK(second >= 0);

  fixture.layout.moveColumn(first, second);
  CHECK_EQ(fixture.layout.columnOf(stub(0)), second);
  CHECK_EQ(fixture.layout.columnOf(stub(1)), first);
}

UMBRIEL_TEST(horizontalConsumePullsTheVisualNeighborIntoAGroup) {
  Fixture fixture;
  fixture.addLeaves(3);
  fixture.layout.arrange(kUsable);

  CHECK(fixture.layout.targetBox(stub(0)).x < fixture.layout.targetBox(stub(2)).x);
  CHECK(fixture.layout.consume(stub(2), -1));
  CHECK_EQ(fixture.layout.columnOf(stub(0)), fixture.layout.columnOf(stub(2)));
  CHECK_EQ(fixture.layout.targetBox(stub(0)).x, fixture.layout.targetBox(stub(2)).x);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).y, fixture.layout.targetBox(stub(2)).y);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).width, fixture.layout.targetBox(stub(2)).width);
  CHECK(fixture.layout.columnOf(stub(1)) != fixture.layout.columnOf(stub(2)));
}

UMBRIEL_TEST(consumeFromLeavesDwindleAlone) {
  Fixture fixture;
  fixture.addLeaves(2);
  fixture.layout.arrange(kUsable);
  const wlr_box first = fixture.layout.targetBox(stub(0));
  const wlr_box second = fixture.layout.targetBox(stub(1));
  // A dwindle leaf holds one window, so there is no container to pull a window out of.
  CHECK(!fixture.layout.consumeFrom(stub(0), 1));
  CHECK(!fixture.layout.consumeFrom(stub(1), -1));
  CHECK_EQ(fixture.layout.targetBox(stub(0)).x, first.x);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).width, first.width);
  CHECK_EQ(fixture.layout.targetBox(stub(1)).x, second.x);
  CHECK_EQ(fixture.layout.targetBox(stub(1)).width, second.width);
}

UMBRIEL_TEST(expelAtTheWorkspaceEdgeSplitsTheWindowOut) {
  Fixture fixture;
  fixture.addLeaves(2);
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.consume(stub(0), 1));
  CHECK_EQ(fixture.layout.columns().size(), size_t{1});

  CHECK(fixture.layout.expel(stub(0), 1));
  fixture.layout.arrange(kUsable);
  const wlr_box kept = fixture.layout.targetBox(stub(1));
  const wlr_box extracted = fixture.layout.targetBox(stub(0));
  CHECK(fixture.layout.columnOf(stub(0)) != fixture.layout.columnOf(stub(1)));
  CHECK(kept.x < extracted.x);
  CHECK(!overlaps(kept, extracted));
}

UMBRIEL_TEST(verticalConsumePullsTheNeighborAboveIntoAGroup) {
  Fixture fixture;
  fixture.addLeaves(3);
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.targetBox(stub(1)).y < fixture.layout.targetBox(stub(2)).y);
  CHECK_EQ(fixture.layout.targetBox(stub(1)).x, fixture.layout.targetBox(stub(2)).x);

  CHECK(fixture.layout.consumeOnAxis(stub(2), false, -1));
  CHECK_EQ(fixture.layout.columnOf(stub(1)), fixture.layout.columnOf(stub(2)));
  CHECK_EQ(fixture.layout.targetBox(stub(1)).x, fixture.layout.targetBox(stub(2)).x);
  CHECK_EQ(fixture.layout.targetBox(stub(1)).y, fixture.layout.targetBox(stub(2)).y);
  CHECK(fixture.layout.columnOf(stub(0)) != fixture.layout.columnOf(stub(2)));
}

UMBRIEL_TEST(horizontalExpelDoesNotSwapWithAVerticalNeighbor) {
  Fixture fixture;
  fixture.addLeaves(3);
  fixture.layout.arrange(kUsable);

  const wlr_box topRight = fixture.layout.targetBox(stub(1));
  const wlr_box bottomRight = fixture.layout.targetBox(stub(2));
  CHECK_EQ(topRight.x, bottomRight.x);
  CHECK(topRight.y < bottomRight.y);
  CHECK(!fixture.layout.expel(stub(1), 1));
}

UMBRIEL_TEST(swapViewsAcrossLeavesKeepsGeometryWithTheSlots) {
  Fixture fixture;
  fixture.addLeaves(3);
  fixture.layout.arrange(kUsable);
  const wlr_box firstSlot = fixture.layout.targetBox(stub(0));
  const wlr_box secondSlot = fixture.layout.targetBox(stub(2));

  CHECK(fixture.layout.swapViews(stub(0), stub(2)));
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.columnOf(stub(2)), 0);
  CHECK_EQ(fixture.layout.targetBox(stub(2)).x, firstSlot.x);
  CHECK_EQ(fixture.layout.targetBox(stub(2)).y, firstSlot.y);
  CHECK_EQ(fixture.layout.targetBox(stub(2)).width, firstSlot.width);
  CHECK_EQ(fixture.layout.targetBox(stub(2)).height, firstSlot.height);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).x, secondSlot.x);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).y, secondSlot.y);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).width, secondSlot.width);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).height, secondSlot.height);
}

UMBRIEL_TEST(unknownViewHasNoColumn) {
  Fixture fixture;
  fixture.addLeaves(2);
  CHECK_EQ(fixture.layout.columnOf(stub(99)), -1);
  CHECK_EQ(fixture.layout.columnOf(nullptr), -1);
}

UMBRIEL_TEST(everyLeafIsOnRowZero) {
  // Dwindle has no row concept; the whole tree is flattened to columns.
  Fixture fixture;
  fixture.addLeaves(3);
  for (int i = 0; i < 3; ++i) {
    CHECK_EQ(fixture.layout.rowOf(stub(i)), 0);
  }
}

UMBRIEL_TEST(removingCollapsesTheSiblingIntoTheParent) {
  Fixture fixture;
  fixture.addLeaves(2);
  fixture.layout.removeView(stub(1));
  CHECK_EQ(fixture.layout.columns().size(), size_t{1});

  fixture.layout.arrange(kUsable);
  // The survivor reclaims the whole area rather than keeping half of a split.
  const wlr_box box = fixture.layout.targetBox(stub(0));
  CHECK_EQ(box.width, kUsable.width - 2 * fixture.config.edgePad);
  CHECK_EQ(box.height, kUsable.height - 2 * fixture.config.edgePad);
}

UMBRIEL_TEST(removingEveryViewEmptiesTheTree) {
  Fixture fixture;
  fixture.addLeaves(3);
  for (int i = 0; i < 3; ++i) {
    fixture.layout.removeView(stub(i));
  }
  CHECK_EQ(fixture.layout.columns().size(), size_t{0});
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).width, 0);
}

UMBRIEL_TEST(removingAnUnknownViewIsHarmless) {
  Fixture fixture;
  fixture.addLeaves(2);
  fixture.layout.removeView(stub(99));
  fixture.layout.removeView(nullptr);
  CHECK_EQ(fixture.layout.columns().size(), size_t{2});
}

// tiling geometry
UMBRIEL_TEST(twoLeavesSplitTheAreaWithoutOverlapping) {
  Fixture fixture;
  fixture.addLeaves(2);
  fixture.layout.arrange(kUsable);

  const wlr_box first = fixture.layout.targetBox(stub(0));
  const wlr_box second = fixture.layout.targetBox(stub(1));

  CHECK(!overlaps(first, second));
  CHECK(first.width > 0);
  CHECK(second.width > 0);
  // A 1280x720 area splits horizontally first, so the two share a top edge.
  CHECK_EQ(first.y, second.y);
  CHECK_EQ(first.height, second.height);
}

UMBRIEL_TEST(leavesNeverOverlapOrLeaveTheUsableArea) {
  Fixture fixture;
  fixture.addLeaves(6);
  fixture.layout.arrange(kUsable);

  const wlr_box bounds{
      kUsable.x + fixture.config.edgePad,
      kUsable.y + fixture.config.edgePad,
      kUsable.width - 2 * fixture.config.edgePad,
      kUsable.height - 2 * fixture.config.edgePad,
  };

  for (int i = 0; i < 6; ++i) {
    const wlr_box box = fixture.layout.targetBox(stub(i));
    CHECK(box.width > 0);
    CHECK(box.height > 0);
    CHECK(box.x >= bounds.x);
    CHECK(box.y >= bounds.y);
    CHECK(box.x + box.width <= bounds.x + bounds.width);
    CHECK(box.y + box.height <= bounds.y + bounds.height);

    for (int j = i + 1; j < 6; ++j) {
      CHECK(!overlaps(box, fixture.layout.targetBox(stub(j))));
    }
  }
}

UMBRIEL_TEST(splitsFollowTheLongerEdgeOnALandscapeArea) {
  Fixture fixture;
  fixture.addLeaves(3);
  fixture.layout.arrange(kUsable);

  const wlr_box first = fixture.layout.targetBox(stub(0));
  const wlr_box second = fixture.layout.targetBox(stub(1));
  const wlr_box third = fixture.layout.targetBox(stub(2));

  // 1260x700 is wider than tall, so the first split is horizontal (side by
  // side). Each 624x700 half is taller than wide, so the second stacks.
  CHECK(first.x != second.x);
  CHECK_EQ(second.x, third.x);
  CHECK(second.y != third.y);
}

UMBRIEL_TEST(setHeightFractionResizesAStackedLeaf) {
  Fixture fixture;
  fixture.addLeaves(3);
  fixture.layout.arrange(kUsable);

  CHECK(fixture.layout.setHeightFraction(stub(2), 0.7));
  CHECK_NEAR(fixture.layout.heightFraction(stub(2)), 0.7, 1e-9);
  fixture.layout.arrange(kUsable);

  const int stackingExtent = kUsable.height - 2 * fixture.config.edgePad;
  const int expectedHeight = static_cast<int>(std::lround(0.7 * stackingExtent)) - fixture.config.totalGap / 2;
  CHECK_NEAR(fixture.layout.targetBox(stub(2)).height, expectedHeight, 1);
}

UMBRIEL_TEST(setHeightFractionRejectsAFullHeightLeaf) {
  Fixture fixture;
  fixture.addLeaves(3);
  fixture.layout.arrange(kUsable);
  CHECK(!fixture.layout.setHeightFraction(stub(0), 0.7));
  CHECK_NEAR(fixture.layout.heightFraction(stub(0)), 1.0, 1e-9);
}

UMBRIEL_TEST(directionalFocusFollowsScreenGeometry) {
  Fixture fixture;
  fixture.layout.insertView(stub(0), 0);
  fixture.layout.arrange(kUsable);
  fixture.layout.insertView(stub(1), 1);
  fixture.layout.arrange(kUsable);
  fixture.layout.insertView(stub(2), 2);
  fixture.layout.arrange(kUsable);

  const wlr_box left = fixture.layout.targetBox(stub(0));
  const wlr_box upperRight = fixture.layout.targetBox(stub(1));
  const wlr_box lowerRight = fixture.layout.targetBox(stub(2));
  CHECK(left.x < lowerRight.x);
  CHECK_EQ(upperRight.x, lowerRight.x);
  CHECK(upperRight.y < lowerRight.y);

  const auto leftTarget = fixture.layout.focusHorizontalLeaf(stub(2), -1);
  const auto upTarget = fixture.layout.focusVerticalLeaf(stub(2), -1);
  const auto rightBoundary = fixture.layout.focusHorizontalLeaf(stub(1), 1);
  CHECK(leftTarget.has_value());
  CHECK(upTarget.has_value());
  CHECK(rightBoundary.has_value());
  if (leftTarget.has_value() && upTarget.has_value() && rightBoundary.has_value()) {
    CHECK_EQ(*leftTarget, stub(0));
    CHECK_EQ(*upTarget, stub(1));
    CHECK_EQ(*rightBoundary, nullptr);
  }
}

UMBRIEL_TEST(directionalMoveRefreshesScreenGeometryImmediately) {
  Fixture fixture;
  fixture.layout.insertView(stub(0), 0);
  fixture.layout.arrange(kUsable);
  fixture.layout.insertView(stub(1), 1);
  fixture.layout.arrange(kUsable);
  fixture.layout.insertView(stub(2), 2);
  fixture.layout.arrange(kUsable);

  const auto leftTarget = fixture.layout.focusHorizontalLeaf(stub(2), -1);
  CHECK(leftTarget.has_value());
  if (!leftTarget.has_value() || *leftTarget == nullptr) {
    return;
  }
  fixture.layout.moveColumn(fixture.layout.columnOf(stub(2)), fixture.layout.columnOf(*leftTarget));

  // A repeated key action can arrive before the deferred arrange. Directional
  // lookup must already see the moved view in its new left-hand tile.
  const auto rightTarget = fixture.layout.focusHorizontalLeaf(stub(2), 1);
  CHECK(rightTarget.has_value());
  if (rightTarget.has_value()) {
    CHECK_EQ(*rightTarget, stub(1));
  }
}

UMBRIEL_TEST(verticalMoveCrossesNestedBranchesWithoutDisplacingTiles) {
  Fixture fixture;
  for (int i = 0; i < 5; ++i) {
    fixture.layout.insertView(stub(i), i);
    fixture.layout.arrange(kUsable);
  }

  const wlr_box upperRight = fixture.layout.targetBox(stub(1));
  const wlr_box lowerLeft = fixture.layout.targetBox(stub(2));
  CHECK_EQ(upperRight.x, lowerLeft.x);
  CHECK(upperRight.y < lowerLeft.y);

  // No arrange between the moves: a repeated key press must see the geometry the previous move produced.
  CHECK(fixture.layout.moveViewVertical(stub(2), -1));
  const wlr_box entered = fixture.layout.targetBox(stub(1));
  CHECK_EQ(fixture.layout.targetBox(stub(2)).y, upperRight.y);
  CHECK_EQ(entered.y, upperRight.y);
  CHECK(entered.width < upperRight.width);

  CHECK(fixture.layout.moveViewVertical(stub(2), 1));
  CHECK_EQ(fixture.layout.targetBox(stub(2)).y, lowerLeft.y);
  const wlr_box left = fixture.layout.targetBox(stub(1));
  CHECK_EQ(left.x, upperRight.x);
  CHECK_EQ(left.y, upperRight.y);
  CHECK_EQ(left.width, upperRight.width);
  CHECK_EQ(left.height, upperRight.height);
}

UMBRIEL_TEST(horizontalMoveSplitsTheEnteredTileAlongItsLongerEdge) {
  Fixture fixture;
  for (int i = 0; i < 3; ++i) {
    fixture.layout.insertView(stub(i), i);
    fixture.layout.arrange(kUsable);
  }
  const wlr_box left = fixture.layout.targetBox(stub(0));
  const wlr_box upperRight = fixture.layout.targetBox(stub(1));

  // The tall left tile stacks, and the moved window keeps the lower half it came from.
  CHECK(fixture.layout.moveView(stub(2), true, -1));
  const wlr_box top = fixture.layout.targetBox(stub(0));
  const wlr_box moved = fixture.layout.targetBox(stub(2));
  CHECK_EQ(top.x, left.x);
  CHECK_EQ(top.y, left.y);
  CHECK_EQ(moved.x, left.x);
  CHECK(moved.y > top.y);
  const wlr_box right = fixture.layout.targetBox(stub(1));
  CHECK_EQ(right.y, upperRight.y);
  CHECK_EQ(right.height, left.height);
}

UMBRIEL_TEST(moveTowardALoneSiblingTradesSides) {
  Fixture fixture;
  fixture.addLeaves(2);
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.setResizeBoundary(stub(0), WLR_EDGE_RIGHT, 0.7));
  fixture.layout.arrange(kUsable);
  const wlr_box left = fixture.layout.targetBox(stub(0));

  CHECK(fixture.layout.moveView(stub(0), true, 1));
  CHECK_EQ(fixture.layout.columns().size(), size_t{2});
  CHECK(fixture.layout.columnOf(stub(0)) != fixture.layout.columnOf(stub(1)));
  const wlr_box moved = fixture.layout.targetBox(stub(0));
  const wlr_box other = fixture.layout.targetBox(stub(1));
  CHECK(other.x < moved.x);
  CHECK(moved.width < left.width);
  CHECK(std::abs(moved.width - other.width) <= fixture.config.totalGap);
}

UMBRIEL_TEST(moveTowardTheContentEdgeIsRefused) {
  Fixture fixture;
  fixture.addLeaves(3);
  fixture.layout.arrange(kUsable);
  const wlr_box before = fixture.layout.targetBox(stub(0));

  CHECK(!fixture.layout.moveView(stub(0), true, -1));
  CHECK(!fixture.layout.moveViewVertical(stub(0), -1));
  CHECK(!fixture.layout.moveViewVertical(stub(0), 1));
  CHECK(!fixture.layout.moveView(stub(1), true, 1));
  CHECK_EQ(fixture.layout.columnOf(stub(0)), 0);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).width, before.width);
}

UMBRIEL_TEST(focusPeersSpanTheCrossedSubtree) {
  Fixture fixture;
  for (int i = 0; i < 3; ++i) {
    fixture.layout.insertView(stub(i), i);
    fixture.layout.arrange(kUsable);
  }

  // stub(0) fills the left half; stub(1) and stub(2) split the right one.
  const auto rightTarget = fixture.layout.focusHorizontalLeaf(stub(0), 1);
  CHECK(rightTarget.has_value());
  const std::vector<View*> peers = fixture.layout.focusPeers(stub(0), rightTarget.value_or(nullptr));
  CHECK_EQ(peers.size(), size_t{2});
  CHECK(std::ranges::find(peers, stub(1)) != peers.end());
  CHECK(std::ranges::find(peers, stub(2)) != peers.end());
  CHECK(std::ranges::find(peers, stub(0)) == peers.end());
}

UMBRIEL_TEST(focusPeersStayLocalWithinASplit) {
  Fixture fixture;
  for (int i = 0; i < 3; ++i) {
    fixture.layout.insertView(stub(i), i);
    fixture.layout.arrange(kUsable);
  }

  // Moving between the two right-hand siblings enters no wider group, and the
  // single left leaf is a group of one: neither offers an alternative.
  CHECK(fixture.layout.focusPeers(stub(1), stub(2)).size() < size_t{2});
  CHECK(fixture.layout.focusPeers(stub(2), stub(0)).size() < size_t{2});
  CHECK(fixture.layout.focusPeers(stub(0), nullptr).empty());
}

UMBRIEL_TEST(splitsFollowTheLongerEdgeOnAPortraitArea) {
  Fixture fixture;
  fixture.addLeaves(3);
  fixture.layout.arrange(kPortraitUsable);

  const wlr_box first = fixture.layout.targetBox(stub(0));
  const wlr_box second = fixture.layout.targetBox(stub(1));
  const wlr_box third = fixture.layout.targetBox(stub(2));

  // 1060x1900 is taller than wide, so the first split stacks. Each 1060x944
  // half is wider than tall, so the second goes side by side.
  CHECK_EQ(first.x, second.x);
  CHECK(first.y != second.y);
  CHECK(second.x != third.x);
  CHECK_EQ(second.y, third.y);
}

UMBRIEL_TEST(unlockedSplitsReorientWhenAreaChangesShape) {
  Fixture fixture;
  fixture.addLeaves(3);
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.targetBox(stub(1)).x, fixture.layout.targetBox(stub(2)).x);

  CHECK(fixture.layout.setResizeBoundary(stub(0), WLR_EDGE_RIGHT, 0.1));
  fixture.layout.arrange(kUsable);

  const wlr_box second = fixture.layout.targetBox(stub(1));
  const wlr_box third = fixture.layout.targetBox(stub(2));
  CHECK(second.x != third.x);
  CHECK_EQ(second.y, third.y);
}

UMBRIEL_TEST(preserveSplitKeepsResolvedAxisWhenAreaChangesShape) {
  Fixture fixture;
  fixture.config.dwindle.preserveSplit = true;
  fixture.addLeaves(3);
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.targetBox(stub(1)).x, fixture.layout.targetBox(stub(2)).x);

  CHECK(fixture.layout.setResizeBoundary(stub(0), WLR_EDGE_RIGHT, 0.1));
  fixture.layout.arrange(kUsable);

  const wlr_box second = fixture.layout.targetBox(stub(1));
  const wlr_box third = fixture.layout.targetBox(stub(2));
  CHECK_EQ(second.x, third.x);
  CHECK(second.y != third.y);
}

UMBRIEL_TEST(removingFullHeightLeafReorientsSurvivingPair) {
  Fixture fixture;
  fixture.addLeaves(3);
  fixture.layout.arrange(kUsable);
  fixture.layout.removeView(stub(0));
  fixture.layout.arrange(kUsable);

  const wlr_box first = fixture.layout.targetBox(stub(1));
  const wlr_box second = fixture.layout.targetBox(stub(2));
  CHECK(first.x != second.x);
  CHECK_EQ(first.y, second.y);
}

UMBRIEL_TEST(preserveSplitKeepsSurvivingPairStackedAfterRemoval) {
  Fixture fixture;
  fixture.config.dwindle.preserveSplit = true;
  fixture.addLeaves(3);
  fixture.layout.arrange(kUsable);
  fixture.layout.removeView(stub(0));
  fixture.layout.arrange(kUsable);

  const wlr_box first = fixture.layout.targetBox(stub(1));
  const wlr_box second = fixture.layout.targetBox(stub(2));
  CHECK_EQ(first.x, second.x);
  CHECK(first.y != second.y);
}

UMBRIEL_TEST(directionalDropKeepsItsAxisWhenPreserveSplitIsOff) {
  Fixture fixture;
  fixture.layout.insertView(stub(0), 0);
  fixture.layout.arrange(kPortraitUsable);
  fixture.layout.insertViewSplitOnView(stub(1), stub(0), WLR_EDGE_RIGHT);
  fixture.layout.arrange(kPortraitUsable);
  const wlr_box first = fixture.layout.targetBox(stub(0));
  const wlr_box second = fixture.layout.targetBox(stub(1));
  CHECK(first.x != second.x);
  CHECK_EQ(first.y, second.y);

  fixture.layout.arrange(kPortraitUsable);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).y, fixture.layout.targetBox(stub(1)).y);
  CHECK(fixture.layout.targetBox(stub(0)).x != fixture.layout.targetBox(stub(1)).x);
}

UMBRIEL_TEST(toggledSplitSurvivesArrangeWhenPreserveSplitIsOff) {
  Fixture fixture;
  fixture.addLeaves(2);
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).y, fixture.layout.targetBox(stub(1)).y);

  CHECK(fixture.layout.toggleSplit(stub(1)));
  fixture.layout.arrange(kUsable);
  fixture.layout.arrange(kUsable);

  const wlr_box first = fixture.layout.targetBox(stub(0));
  const wlr_box second = fixture.layout.targetBox(stub(1));
  CHECK_EQ(first.x, second.x);
  CHECK(first.y != second.y);
}

UMBRIEL_TEST(insertAtAGapSplitsThePrecedingLeaf) {
  Fixture fixture;
  fixture.addLeaves(3);
  fixture.layout.arrange(kUsable);
  const wlr_box preceding = fixture.layout.targetBox(stub(0));

  fixture.layout.insertView(stub(3), 1);
  CHECK_EQ(fixture.layout.columnOf(stub(0)), 0);
  CHECK_EQ(fixture.layout.columnOf(stub(3)), 1);
  CHECK_EQ(fixture.layout.columnOf(stub(1)), 2);
  CHECK_EQ(fixture.layout.columnOf(stub(2)), 3);

  fixture.layout.arrange(kUsable);
  const wlr_box inserted = fixture.layout.targetBox(stub(3));
  CHECK(inserted.x >= preceding.x);
  CHECK(inserted.y >= preceding.y);
  CHECK(inserted.x + inserted.width <= preceding.x + preceding.width);
  CHECK(inserted.y + inserted.height <= preceding.y + preceding.height);
}

UMBRIEL_TEST(insertAtGapZeroPlacesViewAtTheFront) {
  Fixture fixture;
  fixture.addLeaves(2);
  fixture.layout.insertView(stub(2), 0);
  CHECK_EQ(fixture.layout.columnOf(stub(2)), 0);
  CHECK_EQ(fixture.layout.columnOf(stub(0)), 1);
}

UMBRIEL_TEST(insertTowardAPointTakesTheHalfFacingIt) {
  Fixture fixture;
  fixture.addLeaves(1);
  fixture.layout.arrange(kUsable);

  // A landscape leaf splits side by side, so only x picks the side.
  fixture.layout.insertViewToward(stub(1), 1, 100, 700);
  fixture.layout.arrange(kUsable);
  const wlr_box left = fixture.layout.targetBox(stub(1));
  const wlr_box right = fixture.layout.targetBox(stub(0));
  CHECK(left.x < right.x);
  CHECK_EQ(left.y, right.y);

  // The 629x700 right leaf stacks, so only y picks the side.
  fixture.layout.insertViewToward(stub(2), 2, 1270, 100);
  fixture.layout.arrange(kUsable);
  const wlr_box top = fixture.layout.targetBox(stub(2));
  const wlr_box bottom = fixture.layout.targetBox(stub(0));
  CHECK_EQ(top.x, right.x);
  CHECK(top.y < bottom.y);
}

UMBRIEL_TEST(gapsSeparateSiblings) {
  Fixture fixture;
  fixture.addLeaves(2);
  fixture.layout.arrange(kUsable);

  const wlr_box first = fixture.layout.targetBox(stub(0));
  const wlr_box second = fixture.layout.targetBox(stub(1));
  CHECK_EQ(second.x - (first.x + first.width), fixture.config.totalGap);
}

UMBRIEL_TEST(targetBoxOfAnUnknownViewIsEmpty) {
  Fixture fixture;
  fixture.addLeaves(2);
  fixture.layout.arrange(kUsable);
  const wlr_box box = fixture.layout.targetBox(stub(99));
  CHECK_EQ(box.width, 0);
  CHECK_EQ(box.height, 0);
}

UMBRIEL_TEST(arrangeOnAnEmptyTreeIsHarmless) {
  Fixture fixture;
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.columns().size(), size_t{0});
}

// initial sizing
UMBRIEL_TEST(initialSizeFillsTheAreaForTheFirstLeaf) {
  Fixture fixture;
  const Layout::InitialSize initial = fixture.layout.initialSize(kUsable, false, std::nullopt, std::nullopt, nullptr);

  fixture.addLeaves(1);
  fixture.layout.arrange(kUsable);
  const wlr_box arranged = fixture.layout.targetBox(stub(0));

  // The first leaf owns the whole content area, so the first configure must
  // say so too.
  CHECK_EQ(initial.width, arranged.width);
  CHECK_EQ(initial.height, arranged.height);
}

UMBRIEL_TEST(initialSizeShrinksOnceTheTreeIsPopulated) {
  Fixture fixture;
  const Layout::InitialSize empty = fixture.layout.initialSize(kUsable, false, std::nullopt, std::nullopt, nullptr);
  fixture.addLeaves(1);
  const Layout::InitialSize populated = fixture.layout.initialSize(kUsable, false, std::nullopt, std::nullopt, nullptr);
  CHECK(populated.width < empty.width);
}

UMBRIEL_TEST(initialSizeMatchesTheSplitArrangeWillMake) {
  // The size a view is configured with before it joins the layout must equal
  // the size the layout gives it once it has, or the client's first buffer is
  // wrong and the window resizes on first paint.
  Fixture fixture;
  fixture.addLeaves(1);
  fixture.layout.arrange(kUsable);
  const Layout::InitialSize initial = fixture.layout.initialSize(kUsable, false, std::nullopt, std::nullopt, nullptr);

  fixture.layout.insertView(stub(1), 1);
  fixture.layout.arrange(kUsable);
  const wlr_box arranged = fixture.layout.targetBox(stub(1));
  CHECK_EQ(initial.width, arranged.width);
  CHECK_EQ(initial.height, arranged.height);
}

UMBRIEL_TEST(initialSizeSplitsTheHeightOnAPortraitArea) {
  // Predicting a half-width column on a portrait output configures every new
  // window against the wrong axis.
  Fixture fixture;
  fixture.addLeaves(1);
  fixture.layout.arrange(kPortraitUsable);
  const Layout::InitialSize initial =
      fixture.layout.initialSize(kPortraitUsable, false, std::nullopt, std::nullopt, nullptr);

  fixture.layout.insertView(stub(1), 1);
  fixture.layout.arrange(kPortraitUsable);
  const wlr_box arranged = fixture.layout.targetBox(stub(1));
  CHECK_EQ(initial.width, arranged.width);
  CHECK_EQ(initial.height, arranged.height);
  CHECK(initial.height < initial.width);
}

UMBRIEL_TEST(initialSizeIgnoresARuleExtentFraction) {
  // A scrolling extent means nothing to a splitting layout, so it must not change the answer.
  Fixture fixture;
  fixture.addLeaves(1);
  CHECK_EQ(
      fixture.layout.initialSize(kUsable, false, 1.0 / 3, std::nullopt, nullptr).width,
      fixture.layout.initialSize(kUsable, false, std::nullopt, std::nullopt, nullptr).width
  );
}
UMBRIEL_TEST(initialSizeMatchesTheFocusedSplitAnchor) {
  Fixture fixture;
  fixture.addLeaves(3);
  fixture.layout.arrange(kUsable);
  const Layout::InitialSize initial = fixture.layout.initialSize(kUsable, false, std::nullopt, std::nullopt, stub(0));

  const int anchorColumn = fixture.layout.columnOf(stub(0));
  fixture.layout.insertView(stub(3), anchorColumn + 1);
  fixture.layout.arrange(kUsable);
  const wlr_box arranged = fixture.layout.targetBox(stub(3));
  CHECK_EQ(initial.width, arranged.width);
  CHECK_EQ(initial.height, arranged.height);
}

// hit testing
UMBRIEL_TEST(leafIndexAtFindsTheLeafUnderAPoint) {
  Fixture fixture;
  fixture.addLeaves(2);
  fixture.layout.arrange(kUsable);

  const wlr_box first = fixture.layout.targetBox(stub(0));
  const int index = fixture.layout.leafIndexAt(first.x + first.width / 2.0, first.y + first.height / 2.0);
  CHECK(index >= 0);
  CHECK_EQ(fixture.layout.targetBoxByIndex(index).x, first.x);
}

UMBRIEL_TEST(leafIndexAtMissesOutsideTheArea) {
  Fixture fixture;
  fixture.addLeaves(2);
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.leafIndexAt(-500, -500), -1);
  CHECK_EQ(fixture.layout.leafIndexAt(99999, 99999), -1);
}

// resize boundaries
UMBRIEL_TEST(onlyInternalEdgesAreResizable) {
  Fixture fixture;
  fixture.addLeaves(2);
  fixture.layout.arrange(kUsable);

  // Screen-facing edges are not resizable; the shared boundary is.
  const uint32_t firstEdges = fixture.layout.resizableEdges(stub(0));
  CHECK_EQ(firstEdges & WLR_EDGE_LEFT, uint32_t{0});
  CHECK(firstEdges & WLR_EDGE_RIGHT);

  const uint32_t secondEdges = fixture.layout.resizableEdges(stub(1));
  CHECK(secondEdges & WLR_EDGE_LEFT);
  CHECK_EQ(secondEdges & WLR_EDGE_RIGHT, uint32_t{0});
}

UMBRIEL_TEST(aLoneLeafHasNoResizableEdges) {
  Fixture fixture;
  fixture.addLeaves(1);
  fixture.layout.arrange(kUsable);
  CHECK_EQ(fixture.layout.resizableEdges(stub(0)), uint32_t{0});
}

UMBRIEL_TEST(setResizeBoundaryMovesTheSharedEdge) {
  Fixture fixture;
  fixture.addLeaves(2);
  fixture.layout.arrange(kUsable);
  const int before = fixture.layout.targetBox(stub(0)).width;

  double ratio = 0.0;
  double span = 0.0;
  CHECK(fixture.layout.resizeBoundary(stub(0), WLR_EDGE_RIGHT, &ratio, &span));
  CHECK_NEAR(ratio, 0.5, 1e-6);
  CHECK(span > 0.0);

  CHECK(fixture.layout.setResizeBoundary(stub(0), WLR_EDGE_RIGHT, 0.75));
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.targetBox(stub(0)).width > before);

  // The sibling gives up exactly what the first leaf gained.
  CHECK(!overlaps(fixture.layout.targetBox(stub(0)), fixture.layout.targetBox(stub(1))));
}

UMBRIEL_TEST(resizeBoundaryRejectsAScreenFacingEdge) {
  Fixture fixture;
  fixture.addLeaves(2);
  fixture.layout.arrange(kUsable);
  double ratio = 0.0;
  double span = 0.0;
  CHECK(!fixture.layout.resizeBoundary(stub(0), WLR_EDGE_LEFT, &ratio, &span));
  CHECK(!fixture.layout.setResizeBoundary(stub(0), WLR_EDGE_LEFT, 0.75));
}

UMBRIEL_TEST(cycleWidthBackWalksThePresetsInReverse) {
  Fixture fixture;
  fixture.config.extentPresets = {1.0 / 3.0, 0.5, 2.0 / 3.0};
  fixture.addLeaves(2);
  fixture.layout.arrange(kUsable);

  const int span = kUsable.width - 2 * fixture.config.edgePad - fixture.config.totalGap;

  CHECK(fixture.layout.setWidthFraction(0, 2.0 / 3.0));

  CHECK(fixture.layout.cycleWidth(0, -1));
  fixture.layout.arrange(kUsable);
  CHECK_NEAR(fixture.layout.targetBox(stub(0)).width, static_cast<int>(span * 0.5), 2);

  CHECK(fixture.layout.cycleWidth(0, -1));
  fixture.layout.arrange(kUsable);
  CHECK_NEAR(fixture.layout.targetBox(stub(0)).width, static_cast<int>(span * (1.0 / 3.0)), 2);

  // Wraps back to the last preset.
  CHECK(fixture.layout.cycleWidth(0, -1));
  fixture.layout.arrange(kUsable);
  CHECK_NEAR(fixture.layout.targetBox(stub(0)).width, static_cast<int>(span * (2.0 / 3.0)), 2);
}

UMBRIEL_TEST(cycleWidthWrapsWhenTheNextPresetIsOutOfReach) {
  // A split share tops out at 0.9, short of the 1.0 preset.
  Fixture fixture;
  fixture.config.extentPresets = {0.5, 1.0};
  fixture.addLeaves(2);
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.setWidthFraction(0, 0.5));
  CHECK(fixture.layout.cycleWidth(0, 1));
  CHECK_NEAR(fixture.layout.widthFraction(0), 0.9, 1e-9);
  CHECK(fixture.layout.cycleWidth(0, 1));
  CHECK_NEAR(fixture.layout.widthFraction(0), 0.5, 1e-9);
}

UMBRIEL_TEST(widePresetsWrapInsteadOfStallingASplitShare) {
  // A preset beyond the split ceiling reaches as far as the layout realizes, then wraps; it never parks.
  Fixture fixture;
  fixture.config.extentPresets = {0.5, 1.5};
  fixture.addLeaves(2);
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.setWidthFraction(0, 0.5));
  CHECK(fixture.layout.cycleWidth(0, 1));
  CHECK_NEAR(fixture.layout.widthFraction(0), 0.9, 1e-9);
  CHECK(fixture.layout.cycleWidth(0, 1));
  CHECK_NEAR(fixture.layout.widthFraction(0), 0.5, 1e-9);
}

UMBRIEL_TEST(wideFractionsLandAtTheSingleViewportCeiling) {
  Fixture fixture;
  fixture.addLeaves(2);
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.setWidthFraction(0, 1.5));
  CHECK(fixture.layout.widthFraction(0) <= 1.0);
  CHECK(fixture.layout.maxExtentFraction() == 1.0);
}

UMBRIEL_TEST(resizeEdgesComeFromTileThirds) {
  Fixture fixture;
  fixture.addLeaves(2);
  fixture.layout.arrange(kUsable);

  // Landscape area splits horizontally: leaf 0 is the left half, leaf 1 the right. Only the shared
  // vertical boundary is resizable, so leaf 1 resizes only from its left third.
  const wlr_box right = fixture.layout.targetBox(stub(1));
  const double rightCenterY = right.y + right.height / 2.0;
  CHECK_EQ(
      fixture.layout.resizeEdgesAt(stub(1), right.x + right.width / 6.0, rightCenterY),
      static_cast<uint32_t>(WLR_EDGE_LEFT)
  );
  CHECK_EQ(fixture.layout.resizeEdgesAt(stub(1), right.x + right.width / 2.0, rightCenterY), 0U);
  // Right third proposes the screen-facing right edge, which sanitize drops.
  CHECK_EQ(fixture.layout.resizeEdgesAt(stub(1), right.x + 5.0 * right.width / 6.0, rightCenterY), 0U);

  // Leaf 0's left third proposes the screen-facing left edge, also dropped.
  const wlr_box left = fixture.layout.targetBox(stub(0));
  CHECK_EQ(fixture.layout.resizeEdgesAt(stub(0), left.x + left.width / 6.0, left.y + left.height / 2.0), 0U);
}

UMBRIEL_TEST(cornerNinthGrabsBothInternalBoundaries) {
  Fixture fixture;
  fixture.addLeaves(3);
  fixture.layout.arrange(kUsable);

  // The right half stacks: leaf 1 is top-right, with an internal left boundary (shared with leaf 0)
  // and an internal bottom boundary (shared with leaf 2). Confirm the arrangement before probing.
  CHECK_EQ(fixture.layout.resizableEdges(stub(1)), static_cast<uint32_t>(WLR_EDGE_LEFT | WLR_EDGE_BOTTOM));

  const wlr_box box = fixture.layout.targetBox(stub(1));
  // Bottom-left corner ninth: left third and bottom third both back internal boundaries.
  CHECK_EQ(
      fixture.layout.resizeEdgesAt(stub(1), box.x + box.width / 6.0, box.y + 5.0 * box.height / 6.0),
      static_cast<uint32_t>(WLR_EDGE_LEFT | WLR_EDGE_BOTTOM)
  );
  // Top-right corner ninth proposes right and top, both screen-facing, so nothing survives sanitize.
  CHECK_EQ(fixture.layout.resizeEdgesAt(stub(1), box.x + 5.0 * box.width / 6.0, box.y + box.height / 6.0), 0U);
}

UMBRIEL_TEST(snapshotRestoresTreeTopologyAndSplitRatios) {
  Fixture source;
  source.layout.insertView(stub(0), 0);
  source.layout.insertViewSplitOnView(stub(1), stub(0), WLR_EDGE_RIGHT);
  source.layout.insertViewSplitOnView(stub(2), stub(1), WLR_EDGE_BOTTOM);
  source.layout.insertViewSplitOnView(stub(3), stub(0), WLR_EDGE_LEFT);
  source.layout.arrange(kUsable);
  CHECK(source.layout.setResizeBoundary(stub(0), WLR_EDGE_RIGHT, 0.63));
  CHECK(source.layout.setResizeBoundary(stub(1), WLR_EDGE_BOTTOM, 0.72));
  CHECK(source.layout.setResizeBoundary(stub(3), WLR_EDGE_RIGHT, 0.40));
  source.layout.arrange(kUsable);

  const auto capture = source.layout.captureState();
  Fixture restored;
  CHECK(restored.layout.restoreState(*capture.snapshot, capture.members));
  restored.layout.arrange(kUsable);

  CHECK_EQ(restored.layout.columns().size(), source.layout.columns().size());
  for (int id = 0; id < 4; ++id) {
    const wlr_box expected = source.layout.targetBox(stub(id));
    const wlr_box actual = restored.layout.targetBox(stub(id));
    CHECK_EQ(actual.x, expected.x);
    CHECK_EQ(actual.y, expected.y);
    CHECK_EQ(actual.width, expected.width);
    CHECK_EQ(actual.height, expected.height);
  }
}

UMBRIEL_TEST(snapshotCollapsesTheParentOfAMissingLeaf) {
  Fixture source;
  source.addLeaves(3);
  source.layout.arrange(kUsable);
  const auto capture = source.layout.captureState();
  auto survivors = capture.members;
  std::erase_if(survivors, [](const auto& member) { return member.view == stub(1); });

  Fixture restored;
  CHECK(restored.layout.restoreState(*capture.snapshot, survivors));
  restored.layout.arrange(kUsable);
  CHECK_EQ(restored.layout.columns().size(), size_t{2});
  CHECK_EQ(restored.layout.columnOf(stub(1)), -1);
  CHECK_EQ(restored.layout.targetBox(stub(0)).height, restored.layout.targetBox(stub(2)).height);
}

UMBRIEL_TEST(snapshotUsesMemberIdsInsteadOfCapturedViewPointers) {
  Fixture source;
  source.layout.insertView(stub(0), 0);
  source.layout.insertViewSplitOnView(stub(1), stub(0), WLR_EDGE_RIGHT);
  source.layout.insertViewSplitOnView(stub(2), stub(1), WLR_EDGE_BOTTOM);
  const auto capture = source.layout.captureState();
  auto remapped = capture.members;
  for (auto& member : remapped) {
    member.view = stub(10 + static_cast<int>(member.id));
  }
  std::ranges::reverse(remapped);

  Fixture restored;
  CHECK(restored.layout.restoreState(*capture.snapshot, remapped));
  restored.layout.arrange(kUsable);
  CHECK(restored.layout.targetBox(stub(10)).x < restored.layout.targetBox(stub(11)).x);
  CHECK_EQ(restored.layout.targetBox(stub(11)).x, restored.layout.targetBox(stub(12)).x);
  CHECK(restored.layout.targetBox(stub(11)).y < restored.layout.targetBox(stub(12)).y);
}

UMBRIEL_TEST(maximizedLeafFillsTheLayoutArea) {
  Fixture fixture;
  fixture.addLeaves(3);
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.toggleFullWidth(fixture.layout.columnOf(stub(1))));
  CHECK_EQ(fixture.layout.maximizedView(), stub(1));
  fixture.layout.arrange(kUsable);

  const wlr_box box = fixture.layout.targetBox(stub(1));
  CHECK_EQ(box.x, kUsable.x + fixture.config.edgePad);
  CHECK_EQ(box.y, kUsable.y + fixture.config.edgePad);
  CHECK_EQ(box.width, kUsable.width - 2 * fixture.config.edgePad);
  CHECK_EQ(box.height, kUsable.height - 2 * fixture.config.edgePad);
}

UMBRIEL_TEST(restoringAMaximizedLeafReturnsItsTileAndSplits) {
  Fixture fixture;
  fixture.addLeaves(3);
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.setResizeBoundary(stub(0), WLR_EDGE_RIGHT, 0.63));
  fixture.layout.arrange(kUsable);
  const wlr_box tile = fixture.layout.targetBox(stub(1));

  const int column = fixture.layout.columnOf(stub(1));
  CHECK(fixture.layout.toggleFullWidth(column));
  CHECK(!fixture.layout.toggleFullWidth(column));
  CHECK_EQ(fixture.layout.maximizedView(), nullptr);
  fixture.layout.arrange(kUsable);

  const wlr_box box = fixture.layout.targetBox(stub(1));
  CHECK_EQ(box.x, tile.x);
  CHECK_EQ(box.y, tile.y);
  CHECK_EQ(box.width, tile.width);
  CHECK_EQ(box.height, tile.height);
}

UMBRIEL_TEST(removingTheMaximizedLeafEndsTheMaximize) {
  Fixture fixture;
  fixture.addLeaves(3);
  fixture.layout.arrange(kUsable);
  fixture.layout.setMaximizedView(stub(2));
  fixture.layout.removeView(stub(2));
  CHECK_EQ(fixture.layout.maximizedView(), nullptr);
}

UMBRIEL_TEST(snapshotKeepsTheMaximizedLeaf) {
  Fixture source;
  source.addLeaves(3);
  source.layout.arrange(kUsable);
  CHECK(source.layout.toggleFullWidth(source.layout.columnOf(stub(1))));
  const auto capture = source.layout.captureState();

  Fixture restored;
  CHECK(restored.layout.restoreState(*capture.snapshot, capture.members));
  CHECK_EQ(restored.layout.maximizedView(), stub(1));
}

UMBRIEL_TEST(tabbedLeafAbsorbsItsHorizontalNeighbor) {
  Fixture fixture;
  fixture.addLeaves(2);
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.targetBox(stub(0)).x < fixture.layout.targetBox(stub(1)).x);

  CHECK(fixture.layout.setTabbed(stub(0), true));
  CHECK(!fixture.layout.setTabbed(stub(0), true));
  const int column = fixture.layout.columnOf(stub(0));
  CHECK(column >= 0);
  CHECK(fixture.layout.columns()[static_cast<size_t>(column)].tabs.groupAt(0) != nullptr);

  CHECK(fixture.layout.consume(stub(0), 1));
  CHECK_EQ(fixture.layout.columns().size(), size_t{1});
  CHECK_EQ(fixture.layout.columnOf(stub(0)), fixture.layout.columnOf(stub(1)));
  CHECK_EQ(fixture.layout.targetBox(stub(0)).x, fixture.layout.targetBox(stub(1)).x);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).y, fixture.layout.targetBox(stub(1)).y);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).width, fixture.layout.targetBox(stub(1)).width);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).height, fixture.layout.targetBox(stub(1)).height);

  CHECK(fixture.layout.setTabbed(stub(0), false));
  CHECK_EQ(fixture.layout.columns().size(), size_t{2});
  CHECK(fixture.layout.columnOf(stub(0)) != fixture.layout.columnOf(stub(1)));
}

UMBRIEL_TEST(moveTradesATabGroupAsOneTile) {
  Fixture fixture;
  fixture.addLeaves(2);
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.consume(stub(0), 1));
  fixture.layout.arrange(kUsable);
  fixture.layout.insertView(stub(2), static_cast<int>(fixture.layout.columns().size()));
  fixture.layout.arrange(kUsable);

  CHECK(fixture.layout.moveView(stub(0), true, 1));
  CHECK_EQ(fixture.layout.columnOf(stub(0)), fixture.layout.columnOf(stub(1)));
  CHECK(fixture.layout.columnOf(stub(2)) != fixture.layout.columnOf(stub(0)));
  CHECK_EQ(fixture.layout.targetBox(stub(0)).x, fixture.layout.targetBox(stub(1)).x);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).width, fixture.layout.targetBox(stub(1)).width);
  CHECK(fixture.layout.targetBox(stub(2)).x < fixture.layout.targetBox(stub(0)).x);
  CHECK(fixture.layout.columns()[static_cast<size_t>(fixture.layout.columnOf(stub(0)))].tabs.groupAt(0) != nullptr);
}

UMBRIEL_TEST(moveCarriesATabGroupIntoAnotherTile) {
  Fixture fixture;
  fixture.addLeaves(3);
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.setTabbed(stub(0), true));
  CHECK(fixture.layout.insertTab(stub(3), 0, 1, stub(0)));

  CHECK(fixture.layout.moveView(stub(0), true, 1));
  CHECK_EQ(fixture.layout.columnOf(stub(0)), fixture.layout.columnOf(stub(3)));
  CHECK_EQ(fixture.layout.targetBox(stub(0)).x, fixture.layout.targetBox(stub(3)).x);
  CHECK_EQ(fixture.layout.targetBox(stub(0)).width, fixture.layout.targetBox(stub(3)).width);
  CHECK(fixture.layout.columnOf(stub(1)) != fixture.layout.columnOf(stub(0)));
  CHECK(fixture.layout.columnOf(stub(2)) != fixture.layout.columnOf(stub(0)));
  CHECK(fixture.layout.columns()[static_cast<size_t>(fixture.layout.columnOf(stub(0)))].tabs.groupAt(0) != nullptr);
}

UMBRIEL_TEST(expelSplitsTheGroupsOwnTileAndLeavesTheNeighbor) {
  Fixture fixture;
  fixture.addLeaves(3);
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.setTabbed(stub(1), true));
  CHECK(fixture.layout.consumeOnAxis(stub(1), false, 1));
  fixture.layout.arrange(kUsable);
  const wlr_box neighbor = fixture.layout.targetBox(stub(0));

  CHECK(fixture.layout.expel(stub(1), -1));
  const wlr_box after = fixture.layout.targetBox(stub(0));
  CHECK_EQ(after.x, neighbor.x);
  CHECK_EQ(after.y, neighbor.y);
  CHECK_EQ(after.width, neighbor.width);
  CHECK_EQ(after.height, neighbor.height);
  CHECK(fixture.layout.columnOf(stub(1)) != fixture.layout.columnOf(stub(2)));
  CHECK(fixture.layout.targetBox(stub(1)).x >= neighbor.x + neighbor.width);
}

UMBRIEL_TEST(consumeFromPullsOnlyTheShownTab) {
  Fixture fixture;
  fixture.addLeaves(3);
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.setTabbed(stub(1), true));
  CHECK(fixture.layout.consumeOnAxis(stub(1), false, 1));
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.setTabbed(stub(0), true));

  CHECK(fixture.layout.consumeFrom(stub(0), 1));
  CHECK_EQ(fixture.layout.columnOf(stub(0)), fixture.layout.columnOf(stub(1)));
  CHECK(fixture.layout.columnOf(stub(2)) != fixture.layout.columnOf(stub(0)));
  CHECK_EQ(fixture.layout.columns().size(), size_t{2});
}

UMBRIEL_TEST(newTabLandsAfterTheActiveTab) {
  Fixture fixture;
  fixture.config.tabs.newTabPosition = umbriel::NewTabPosition::AfterActive;
  fixture.addLeaves(2);
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.consume(stub(0), 1));
  fixture.layout.arrange(kUsable);
  fixture.layout.insertView(stub(2), static_cast<int>(fixture.layout.columns().size()));
  fixture.layout.arrange(kUsable);

  CHECK(fixture.layout.consume(stub(0), 1));
  const int column = fixture.layout.columnOf(stub(0));
  const std::vector<View*>& views = fixture.layout.columns()[static_cast<size_t>(column)].views;
  CHECK_EQ(views.size(), size_t{3});
  CHECK_EQ(views[0], stub(0));
  CHECK_EQ(views[1], stub(2));
  CHECK_EQ(views[2], stub(1));
}

UMBRIEL_TEST(focusPeersEnterAGroupOnItsShownTab) {
  Fixture fixture;
  fixture.addLeaves(3);
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.setTabbed(stub(1), true));
  CHECK(fixture.layout.consumeOnAxis(stub(1), false, 1));
  fixture.layout.arrange(kUsable);

  const std::vector<View*> peers = fixture.layout.focusPeers(stub(0), stub(2));
  CHECK_EQ(peers.size(), size_t{1});
  CHECK_EQ(peers.front(), stub(1));
}

UMBRIEL_TEST(untabbingThreeWindowsKeepsTheShownWindowAtHalf) {
  Fixture fixture;
  fixture.addLeaves(1);
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.setTabbed(stub(0), true));
  CHECK(fixture.layout.insertTab(stub(1), 0, 1, stub(0)));
  CHECK(fixture.layout.insertTab(stub(2), 0, 2, stub(0)));
  const int tile = fixture.layout.targetBox(stub(0)).width;

  CHECK(fixture.layout.setTabbed(stub(0), false));
  fixture.layout.arrange(kUsable);
  const int kept = fixture.layout.targetBox(stub(0)).width;
  CHECK(kept > tile / 3);
  CHECK_EQ(fixture.layout.columns().size(), size_t{3});
}

UMBRIEL_TEST(swapWithinAGroupReordersItsTabs) {
  Fixture fixture;
  fixture.addLeaves(1);
  fixture.layout.arrange(kUsable);
  CHECK(fixture.layout.setTabbed(stub(0), true));
  CHECK(fixture.layout.insertTab(stub(1), 0, 1, stub(0)));

  CHECK(fixture.layout.swapViews(stub(0), stub(1)));
  CHECK_EQ(fixture.layout.columns().size(), size_t{1});
  const std::vector<View*>& views = fixture.layout.columns().front().views;
  CHECK_EQ(views[0], stub(1));
  CHECK_EQ(views[1], stub(0));
}

int main() { return RUN_TESTS(); }
