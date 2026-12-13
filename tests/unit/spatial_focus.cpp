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

UMBRIEL_TEST(alignedWindowsBeatDiagonalsAndTiesKeepCandidateOrder) {
  const auto source = box(1, 0, 0);
  // Edge contact has zero perpendicular overlap, even if its center is closer along the direction of travel.
  const std::array candidates{box(2, 1, 100), box(3, 80, 0), box(4, 40, 30), box(5, 40, 10), box(6, 40, -10)};
  CHECK_EQ(umbriel::spatialFocusNeighbor(source, candidates, true, 1), candidates[3].view);
  CHECK_EQ(umbriel::spatialFocusNeighbor(source, candidates, false, 1), candidates[3].view);
  CHECK_EQ(umbriel::spatialFocusNeighbor(source, candidates, false, -1), candidates[4].view);
}

UMBRIEL_TEST(requireStrictlyForwardCentersAndNonemptyBoxes) {
  const auto source = box(1, 0, 0);
  const std::array candidates{box(2, -1, 0, 102), box(3, 80, 0, 0), box(4, 30, 0, 100, 0), box(5, -30, 300)};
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
