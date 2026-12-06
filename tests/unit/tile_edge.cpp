#include "check.h"
#include "layout/layout.h"

#include <array>

extern "C" {
#include <wlr/util/box.h>
#include <wlr/util/edges.h>
}

using umbriel::tileEdgeAt;
using umbriel::unsharedStartEdges;

namespace {
  constexpr int kSpacing = 10;
  // Column A beside a column split into rows B1 over B2, kSpacing apart.
  constexpr std::array<wlr_box, 3> kTiles{{
      {.x = 0, .y = 0, .width = 500, .height = 1000},
      {.x = 510, .y = 0, .width = 500, .height = 495},
      {.x = 510, .y = 505, .width = 500, .height = 495},
  }};
  constexpr size_t kA = 0;
  constexpr size_t kB1 = 1;
  constexpr size_t kB2 = 2;
} // namespace

UMBRIEL_TEST(eachTileOwnsTheHalfOfTheGapBesideIt) {
  const auto left = tileEdgeAt(kTiles, kSpacing, 503, 200);
  CHECK(left.has_value());
  CHECK_EQ(left->tile, kA);
  CHECK_EQ(left->edges, static_cast<uint32_t>(WLR_EDGE_RIGHT));

  const auto right = tileEdgeAt(kTiles, kSpacing, 507, 200);
  CHECK(right.has_value());
  CHECK_EQ(right->tile, kB1);
  CHECK_EQ(right->edges, static_cast<uint32_t>(WLR_EDGE_LEFT));
}

UMBRIEL_TEST(theGapBetweenRowsResizesTheirHeights) {
  const auto upper = tileEdgeAt(kTiles, kSpacing, 700, 497);
  CHECK(upper.has_value());
  CHECK_EQ(upper->tile, kB1);
  CHECK_EQ(upper->edges, static_cast<uint32_t>(WLR_EDGE_BOTTOM));

  const auto lower = tileEdgeAt(kTiles, kSpacing, 700, 502);
  CHECK(lower.has_value());
  CHECK_EQ(lower->tile, kB2);
  CHECK_EQ(lower->edges, static_cast<uint32_t>(WLR_EDGE_TOP));
}

UMBRIEL_TEST(whereGapsCrossBothEdgesResize) {
  const auto hit = tileEdgeAt(kTiles, kSpacing, 507, 497);
  CHECK(hit.has_value());
  CHECK_EQ(hit->tile, kB1);
  CHECK_EQ(hit->edges, static_cast<uint32_t>(WLR_EDGE_LEFT | WLR_EDGE_BOTTOM));
}

UMBRIEL_TEST(outerEdgesResizeToo) {
  const auto right = tileEdgeAt(kTiles, kSpacing, 1013, 200);
  CHECK(right.has_value());
  CHECK_EQ(right->tile, kB1);
  CHECK_EQ(right->edges, static_cast<uint32_t>(WLR_EDGE_RIGHT));

  const auto bottom = tileEdgeAt(kTiles, kSpacing, 250, 1003);
  CHECK(bottom.has_value());
  CHECK_EQ(bottom->tile, kA);
  CHECK_EQ(bottom->edges, static_cast<uint32_t>(WLR_EDGE_BOTTOM));
}

UMBRIEL_TEST(insideATileHitsNothing) { CHECK(!tileEdgeAt(kTiles, kSpacing, 250, 500).has_value()); }

UMBRIEL_TEST(beyondHalfTheSpacingHitsNothing) { CHECK(!tileEdgeAt(kTiles, kSpacing, 1016, 200).has_value()); }

UMBRIEL_TEST(aStartEdgeWithATileAcrossIsShared) {
  CHECK_EQ(unsharedStartEdges(kTiles, kSpacing, kB1, 507, 200), static_cast<uint32_t>(WLR_EDGE_TOP));
  CHECK_EQ(unsharedStartEdges(kTiles, kSpacing, kB2, 700, 502), 0U);
}

UMBRIEL_TEST(startEdgesAtTheOuterSideAreUnshared) {
  CHECK_EQ(unsharedStartEdges(kTiles, kSpacing, kA, -3, -3), static_cast<uint32_t>(WLR_EDGE_LEFT | WLR_EDGE_TOP));
}

int main() { return RUN_TESTS(); }
