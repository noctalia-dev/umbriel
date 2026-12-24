// Adapted from trivisa-itihasa/umbriel-glass, patch 0003 by trivisa-itihasa (MIT, see LICENSE).
// https://github.com/trivisa-itihasa/umbriel-glass/tree/7d3983f82752e84a9e8e2fc8819dd49712f90acd
// Outlines recovered from ext_background_effect_v1 regions. The bar and panel regions are what Noctalia 5.8 sends.
#include "scene/glass_shape.h"

#include "check.h"

// clang-format off
#include <cmath> // IWYU pragma: keep
#include "wlr.h"
// clang-format on
#include <initializer_list>
#include <vector>

namespace {

  constexpr wlr_box kNowhere{};

  std::vector<umbriel::GlassBody> bodies(std::initializer_list<wlr_box> rects, const wlr_box& output = kNowhere) {
    pixman_region32_t region;
    pixman_region32_init(&region);
    for (const wlr_box& r : rects) {
      pixman_region32_union_rect(
          &region, &region, r.x, r.y, static_cast<unsigned>(r.width), static_cast<unsigned>(r.height)
      );
    }
    auto result = umbriel::glassBodies(region, output);
    pixman_region32_fini(&region);
    return result;
  }

  bool near(float value, float expected) { return std::abs(value - expected) < 1.0F; }

  bool boxIs(const wlr_box& box, int x, int y, int width, int height) {
    return box.x == x && box.y == y && box.width == width && box.height == height;
  }

} // namespace

UMBRIEL_TEST(barFlaresAlongTheOutputEdge) {
  const auto result = bodies(
      {{17, 0, 1094, 1},
       {19, 1, 1090, 1},
       {20, 2, 1088, 1},
       {21, 3, 1086, 1},
       {22, 4, 1084, 1},
       {23, 5, 1082, 2},
       {24, 7, 1080, 15},
       {25, 22, 1078, 4},
       {26, 26, 1076, 2},
       {27, 28, 1074, 1},
       {28, 29, 1072, 1},
       {29, 30, 1070, 1},
       {30, 31, 1068, 1},
       {32, 32, 1064, 1},
       {36, 33, 1056, 1}},
      {0, 0, 1128, 720}
  );
  CHECK_EQ(result.size(), 1U);
  const auto& bar = result.at(0);
  CHECK(boxIs(bar.box, 24, 0, 1080, 34));
  CHECK(boxIs(bar.area, 17, 0, 1094, 34));
  CHECK(near(bar.radii[0], -10.0F));
  CHECK(near(bar.radii[1], -10.0F));
  CHECK(near(bar.radii[2], 16.0F));
  CHECK(near(bar.radii[3], 16.0F));
  CHECK_EQ(bar.open, static_cast<uint32_t>(umbriel::kEdgeTop));
  CHECK_EQ(bar.flareEdge, static_cast<uint32_t>(umbriel::kEdgeTop));
  CHECK(!bar.flat);
}

UMBRIEL_TEST(attachedPanelLeavesItsSeamOpen) {
  // While it opens, the panel has square top corners and no flares yet.
  const auto result = bodies(
      {{26, 0, 595, 108},
       {27, 108, 593, 4},
       {28, 112, 591, 2},
       {29, 114, 589, 1},
       {30, 115, 587, 1},
       {31, 116, 585, 1},
       {32, 117, 583, 1},
       {34, 118, 579, 1},
       {38, 119, 571, 1}}
  );
  CHECK_EQ(result.size(), 1U);
  CHECK(boxIs(result.at(0).box, 26, 0, 595, 120));
  CHECK_EQ(result.at(0).open, static_cast<uint32_t>(umbriel::kEdgeTop));
  CHECK_EQ(result.at(0).flareEdge, 0U);
  CHECK(near(result.at(0).radii[2], 16.0F));
}

UMBRIEL_TEST(separateCardsAreSeparateBodies) {
  // Two notifications, each with one step of rounding at every corner.
  const auto result = bodies(
      {{11, 10, 298, 1}, {10, 11, 300, 58}, {11, 69, 298, 1}, {11, 80, 298, 1}, {10, 81, 300, 98}, {11, 179, 298, 1}}
  );
  CHECK_EQ(result.size(), 2U);
  CHECK(boxIs(result.at(0).box, 10, 80, 300, 100));
  CHECK(boxIs(result.at(1).box, 10, 10, 300, 60));
  CHECK_EQ(result.at(0).open, 0U);
  CHECK(result.at(0).radii[0] > 0 && result.at(0).radii[3] > 0);
}

UMBRIEL_TEST(fullWidthBarHasOnlyItsInnerEdge) {
  const auto result = bodies({{0, 0, 1280, 32}}, {0, 0, 1280, 720});
  CHECK_EQ(result.size(), 1U);
  CHECK_EQ(result.at(0).open, static_cast<uint32_t>(umbriel::kEdgeTop | umbriel::kEdgeLeft | umbriel::kEdgeRight));
  // The same strip away from the output's edges is a closed slab.
  const auto floating = bodies({{0, 0, 1280, 32}});
  CHECK_EQ(floating.at(0).open, 0U);
}

UMBRIEL_TEST(leftBarFlaresVertically) {
  const auto result =
      bodies({{0, 38, 1, 1}, {0, 39, 3, 1}, {0, 40, 40, 200}, {0, 240, 3, 1}, {0, 241, 1, 1}}, {0, 0, 1280, 720});
  CHECK_EQ(result.size(), 1U);
  CHECK(boxIs(result.at(0).box, 0, 40, 40, 200));
  CHECK_EQ(result.at(0).flareEdge, static_cast<uint32_t>(umbriel::kEdgeLeft));
  CHECK(result.at(0).radii[0] < 0 && result.at(0).radii[2] < 0);
  CHECK_EQ(result.at(0).radii[1], 0.0F);
  CHECK((result.at(0).open & umbriel::kEdgeLeft) != 0);
}

UMBRIEL_TEST(frameAroundTheOutputIsFlat) {
  const auto result = bodies({{0, 0, 200, 10}, {0, 10, 10, 80}, {190, 10, 10, 80}, {0, 90, 200, 10}});
  CHECK_EQ(result.size(), 1U);
  CHECK(result.at(0).flat);
}

UMBRIEL_TEST(largestEightBodiesRetainTheirLenses) {
  const auto result = bodies(
      {{1, 1, 2, 2},
       {1, 5, 4, 2},
       {1, 9, 6, 2},
       {1, 13, 8, 2},
       {1, 17, 10, 2},
       {1, 21, 12, 2},
       {1, 25, 14, 2},
       {1, 29, 16, 2},
       {1, 33, 18, 2}}
  );
  CHECK_EQ(result.size(), 8U);
  CHECK_EQ(result.front().box.width, 18);
  CHECK_EQ(result.back().box.width, 4);
}

UMBRIEL_TEST(complexRegionFallsBackToFlatShading) {
  pixman_region32_t region;
  pixman_region32_init(&region);
  for (int i = 0; i < 600; ++i) {
    pixman_region32_union_rect(&region, &region, i * 2, 0, 1, 10);
  }
  CHECK(umbriel::glassBodies(region, {}).empty());
  pixman_region32_fini(&region);
}

int main() { return RUN_TESTS(); }
