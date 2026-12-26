#include "scene/region_overlay.h"

#include "check.h"
#include "wlr.h"

namespace {
  constexpr wlr_box kOutput{-1000, 100, 1000, 800};

  void checkPlacement(const wlr_box& selection, const wlr_box& hint, int x, int y) {
    const auto box = umbriel::RegionOverlay::placeDimensions(selection, kOutput, 120, 30, 10, hint);
    CHECK_EQ(box.x, x);
    CHECK_EQ(box.y, y);
    CHECK_EQ(box.width, 120);
    CHECK_EQ(box.height, 30);
  }
} // namespace

UMBRIEL_TEST(dimensionsStayBesideTheSelectionAndOnTheOutput) {
  // Above, then below at the top edge, then inside when the selection fills the height.
  checkPlacement({-800, 300, 200, 200}, {}, -800, 260);
  checkPlacement({-800, 100, 200, 200}, {}, -800, 310);
  checkPlacement({-1000, 100, 1000, 800}, {}, -990, 110);
  // A tiny selection in the right corner is pulled back onto the output.
  checkPlacement({-4, 896, 4, 4}, {}, -120, 856);
  // Only the part on this output counts when the selection spans several.
  checkPlacement({-1500, 300, 2000, 200}, {}, -1000, 260);
  // The hint keeps its place.
  checkPlacement({-800, 300, 200, 200}, {-900, 250, 400, 30}, -800, 510);
}

int main() { return RUN_TESTS(); }
