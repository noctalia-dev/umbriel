#include "check.h"
#include "layout/layout.h"

#include <array>

extern "C" {
#include <wlr/util/box.h>
#include <wlr/util/edges.h>
}

using umbriel::tileAcross;
using umbriel::tileEdgeAt;

namespace {
  constexpr int kSpacing = 10;
  constexpr int kInset = 4;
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
  const auto left = tileEdgeAt(kTiles, kSpacing, kInset, 503, 200);
  CHECK(left.has_value());
  CHECK_EQ(left->tile, kA);
  CHECK_EQ(left->edges, static_cast<uint32_t>(WLR_EDGE_RIGHT));

  const auto right = tileEdgeAt(kTiles, kSpacing, kInset, 507, 200);
  CHECK(right.has_value());
  CHECK_EQ(right->tile, kB1);
  CHECK_EQ(right->edges, static_cast<uint32_t>(WLR_EDGE_LEFT));
}

UMBRIEL_TEST(theGapBetweenRowsResizesTheirHeights) {
  const auto upper = tileEdgeAt(kTiles, kSpacing, kInset, 700, 497);
  CHECK(upper.has_value());
  CHECK_EQ(upper->tile, kB1);
  CHECK_EQ(upper->edges, static_cast<uint32_t>(WLR_EDGE_BOTTOM));

  const auto lower = tileEdgeAt(kTiles, kSpacing, kInset, 700, 502);
  CHECK(lower.has_value());
  CHECK_EQ(lower->tile, kB2);
  CHECK_EQ(lower->edges, static_cast<uint32_t>(WLR_EDGE_TOP));
}

UMBRIEL_TEST(whereGapsCrossBothEdgesResize) {
  const auto hit = tileEdgeAt(kTiles, kSpacing, kInset, 507, 497);
  CHECK(hit.has_value());
  CHECK_EQ(hit->tile, kB1);
  CHECK_EQ(hit->edges, static_cast<uint32_t>(WLR_EDGE_LEFT | WLR_EDGE_BOTTOM));
}

UMBRIEL_TEST(outerEdgesResizeToo) {
  const auto right = tileEdgeAt(kTiles, kSpacing, kInset, 1013, 200);
  CHECK(right.has_value());
  CHECK_EQ(right->tile, kB1);
  CHECK_EQ(right->edges, static_cast<uint32_t>(WLR_EDGE_RIGHT));

  const auto bottom = tileEdgeAt(kTiles, kSpacing, kInset, 250, 1003);
  CHECK(bottom.has_value());
  CHECK_EQ(bottom->tile, kA);
  CHECK_EQ(bottom->edges, static_cast<uint32_t>(WLR_EDGE_BOTTOM));
}

UMBRIEL_TEST(theInsetInsideATileHitsItsEdge) {
  const auto hit = tileEdgeAt(kTiles, kSpacing, kInset, 497, 200);
  CHECK(hit.has_value());
  CHECK_EQ(hit->tile, kA);
  CHECK_EQ(hit->edges, static_cast<uint32_t>(WLR_EDGE_RIGHT));
  CHECK(!tileEdgeAt(kTiles, kSpacing, kInset, 495, 200).has_value());
}

UMBRIEL_TEST(insideATileHitsNothing) { CHECK(!tileEdgeAt(kTiles, kSpacing, kInset, 250, 500).has_value()); }

UMBRIEL_TEST(beyondHalfTheSpacingHitsNothing) { CHECK(!tileEdgeAt(kTiles, kSpacing, kInset, 1016, 200).has_value()); }

UMBRIEL_TEST(theTileAcrossAnEdgeIsTheNeighbourBesideThePoint) {
  CHECK_EQ(tileAcross(kTiles, kSpacing, kA, WLR_EDGE_RIGHT, 503, 200), std::optional{kB1});
  CHECK_EQ(tileAcross(kTiles, kSpacing, kA, WLR_EDGE_RIGHT, 503, 800), std::optional{kB2});
  CHECK_EQ(tileAcross(kTiles, kSpacing, kB2, WLR_EDGE_TOP, 700, 502), std::optional{kB1});
}

UMBRIEL_TEST(anOuterEdgeHasNoTileAcross) {
  CHECK(!tileAcross(kTiles, kSpacing, kB1, WLR_EDGE_RIGHT, 1013, 200).has_value());
  CHECK(!tileAcross(kTiles, kSpacing, kA, WLR_EDGE_TOP, 250, -3).has_value());
}

UMBRIEL_TEST(centerThirdIncludesItsBoundariesAndProposesNoTileEdges) {
  constexpr wlr_box box{-300, 100, 900, 600};
  for (const double x : {-0.5, 0., 150., 300., 300.5}) {
    for (const double y : {299.5, 300., 400., 500., 500.5}) {
      const uint32_t horizontal = x < 0 ? WLR_EDGE_LEFT : x > 300 ? WLR_EDGE_RIGHT : WLR_EDGE_NONE;
      const uint32_t vertical = y < 300 ? WLR_EDGE_TOP : y > 500 ? WLR_EDGE_BOTTOM : WLR_EDGE_NONE;
      CHECK_EQ(umbriel::resizeEdgesForPoint(box, x, y), horizontal | vertical);
    }
  }
}

int main() { return RUN_TESTS(); }
