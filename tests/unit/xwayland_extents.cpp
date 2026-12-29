// Pure geometry helpers for Xwayland _GTK_FRAME_EXTENTS.
#include "xwayland/xwayland_extents.h"

#include "check.h"

#include <limits>

namespace {
  using umbriel::contentBoxFromSurface;
  using umbriel::frameExtentsForSurface;
  using umbriel::inflateConfigureForExtents;
  using umbriel::XwaylandBox;
  using umbriel::XwaylandFrameExtents;
} // namespace

UMBRIEL_TEST(zeroExtentsLeaveSurfaceUntouched) {
  const XwaylandFrameExtents zero{};
  CHECK(zero.empty());
  CHECK(contentBoxFromSurface(800, 600, zero) == (XwaylandBox{0, 0, 800, 600}));
  CHECK(inflateConfigureForExtents(100, 50, 800, 600, zero) == (XwaylandBox{100, 50, 800, 600}));
}

UMBRIEL_TEST(onlyofficeExtentsTrimAndInflate) {
  const XwaylandFrameExtents ext = {32, 32, 30, 34};
  CHECK(!ext.empty());
  CHECK_EQ(frameExtentsForSurface(1064, 764, ext), ext);

  const XwaylandBox content = contentBoxFromSurface(1064, 764, ext);
  CHECK(content == (XwaylandBox{32, 30, 1000, 700}));

  const XwaylandBox configured = inflateConfigureForExtents(100, 50, 1000, 700, ext);
  CHECK(configured == (XwaylandBox{68, 20, 1064, 764}));

  // Round-trip: inflating a desired content size and then extracting content returns the original size.
  const XwaylandBox roundTrip = contentBoxFromSurface(configured.width, configured.height, ext);
  CHECK_EQ(roundTrip.width, 1000);
  CHECK_EQ(roundTrip.height, 700);
}

UMBRIEL_TEST(oversizedExtentsFallBackToFullSurface) {
  const XwaylandFrameExtents exact{400, 400, 10, 10};
  CHECK(contentBoxFromSurface(800, 600, exact) == (XwaylandBox{0, 0, 800, 600}));

  const XwaylandFrameExtents huge{std::numeric_limits<int>::max(), std::numeric_limits<int>::max(), 0, 0};
  CHECK(contentBoxFromSurface(800, 600, huge) == (XwaylandBox{0, 0, 800, 600}));

  const XwaylandBox inflated = inflateConfigureForExtents(100, 50, 800, 600, huge);
  CHECK_EQ(inflated.width, std::numeric_limits<int>::max());
  CHECK_EQ(inflated.height, 600);

  const XwaylandFrameExtents invalid{700, 0, 32, 32};
  const XwaylandFrameExtents effective = frameExtentsForSurface(480, 360, invalid);
  CHECK(effective.empty());
  CHECK(inflateConfigureForExtents(100, 50, 480, 360, effective) == (XwaylandBox{100, 50, 480, 360}));
}

int main() { return RUN_TESTS(); }
