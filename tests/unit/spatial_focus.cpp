#include "check.h"
#include "layout/layout.h"

#include <array>
#include <cstdint>

namespace {
  using umbriel::LayoutTarget;
  using umbriel::View;

  LayoutTarget box(uintptr_t id, int x, int y, int width = 100, int height = 100) {
    return {.view = reinterpret_cast<View*>(id), .x = x, .y = y, .width = width, .height = height};
  }
} // namespace

UMBRIEL_TEST(overlappingBoxesRemainReachableByCenter) {
  const auto source = box(1, 417, 133, 534, 360);
  const std::array candidates{box(2, 4, 4, 532, 664), box(3, 540, 4, 532, 326), box(4, 540, 340, 532, 326)};
  CHECK_EQ(umbriel::spatialFocusNeighbor(source, candidates, false, 1), candidates[2].view);
  CHECK_EQ(umbriel::spatialFocusNeighbor(source, candidates, false, -1), candidates[1].view);
  CHECK_EQ(umbriel::spatialFocusNeighbor(source, candidates, true, -1), candidates[0].view);
  CHECK_EQ(umbriel::spatialFocusNeighbor(source, candidates, true, 1), nullptr);
}

UMBRIEL_TEST(nearestCenterWinsWithinTheSectorAndTiesKeepCandidateOrder) {
  const auto source = box(1, 0, 0);
  const std::array candidates{box(2, 90, -100), box(3, 0, -110), box(4, 0, -110)};
  CHECK_EQ(umbriel::spatialFocusNeighbor(source, candidates, false, -1), candidates[1].view);
}

UMBRIEL_TEST(diagonalsBelongToHorizontalSectors) {
  const auto source = box(1, 0, 0);
  const std::array candidates{box(2, -40, 40), box(3, 40, -40)};
  CHECK_EQ(umbriel::spatialFocusNeighbor(source, candidates, true, -1), candidates[0].view);
  CHECK_EQ(umbriel::spatialFocusNeighbor(source, candidates, true, 1), candidates[1].view);
  CHECK_EQ(umbriel::spatialFocusNeighbor(source, candidates, false, -1), nullptr);
  CHECK_EQ(umbriel::spatialFocusNeighbor(source, candidates, false, 1), nullptr);
}

UMBRIEL_TEST(requireStrictlyForwardCentersAndNonemptyBoxes) {
  const auto source = box(1, 0, 0);
  const std::array candidates{box(2, -1, 0, 102), box(3, 80, 0, 0), box(4, 30, 0, 100, 0), box(5, -30, 10)};
  CHECK_EQ(umbriel::spatialFocusNeighbor(source, candidates, true, 1), nullptr);
  CHECK_EQ(umbriel::spatialFocusNeighbor(source, candidates, true, -1), candidates[3].view);
  CHECK_EQ(umbriel::spatialFocusNeighbor(source, candidates, true, 0), nullptr);
  CHECK_EQ(umbriel::spatialFocusNeighbor(box(1, 0, 0, 0), candidates, true, -1), nullptr);
}

UMBRIEL_TEST(halfPixelAndWideCoordinateDifferencesRemainDirectional) {
  const auto source = box(1, INT32_MIN, 0, 1, 1);
  const std::array candidates{box(2, INT32_MAX, 0, 1, 1), box(3, INT32_MIN, 0, 2, 1)};
  CHECK_EQ(umbriel::spatialFocusNeighbor(source, candidates, true, 1), candidates[1].view);
  CHECK_EQ(umbriel::spatialFocusNeighbor(candidates[0], candidates, true, -1), candidates[1].view);
}

int main() { return RUN_TESTS(); }
