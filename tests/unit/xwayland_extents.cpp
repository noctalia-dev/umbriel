// Pure geometry helpers for XWayland _GTK_FRAME_EXTENTS.
#include "xwayland/xwayland_extents.h"

#include "check.h"

#include <limits>

namespace {
  using umbriel::contentBoxFromSurface;
  using umbriel::inflateConfigureForExtents;
  using umbriel::sanitizeFrameExtents;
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
  const XwaylandFrameExtents ext = sanitizeFrameExtents(32, 32, 30, 34);
  CHECK(!ext.empty());
  CHECK(ext == (XwaylandFrameExtents{32, 32, 30, 34}));

  const XwaylandBox content = contentBoxFromSurface(1064, 764, ext);
  CHECK(content == (XwaylandBox{32, 30, 1000, 700}));

  const XwaylandBox configured = inflateConfigureForExtents(100, 50, 1000, 700, ext);
  CHECK(configured == (XwaylandBox{68, 20, 1064, 764}));

  // Round-trip: inflating a desired content size and then extracting content returns the original size.
  const XwaylandBox roundTrip = contentBoxFromSurface(configured.width, configured.height, ext);
  CHECK_EQ(roundTrip.width, 1000);
  CHECK_EQ(roundTrip.height, 700);
}

UMBRIEL_TEST(negativeExtentsClampToZero) {
  const XwaylandFrameExtents ext = sanitizeFrameExtents(-10, 12, -1, 8);
  CHECK(ext == (XwaylandFrameExtents{0, 12, 0, 8}));
  CHECK(contentBoxFromSurface(500, 400, ext) == (XwaylandBox{0, 0, 488, 392}));
}

UMBRIEL_TEST(oversizedExtentsFallBackToFullSurface) {
  const XwaylandFrameExtents exact{400, 400, 10, 10};
  CHECK(contentBoxFromSurface(800, 600, exact) == (XwaylandBox{0, 0, 800, 600}));

  const XwaylandFrameExtents huge{std::numeric_limits<int>::max(), std::numeric_limits<int>::max(), 0, 0};
  CHECK(contentBoxFromSurface(800, 600, huge) == (XwaylandBox{0, 0, 800, 600}));

  const XwaylandBox inflated = inflateConfigureForExtents(100, 50, 800, 600, huge);
  CHECK_EQ(inflated.width, std::numeric_limits<int>::max());
  CHECK_EQ(inflated.height, 600);
}

int main() { return RUN_TESTS(); }
