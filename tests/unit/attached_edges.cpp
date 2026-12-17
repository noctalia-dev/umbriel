#include "layout/attached_edges.h"

#include "check.h"
// clang-format off
#include "wlr.h"
// clang-format on

#include <array>

using umbriel::computeAttachedEdges;

UMBRIEL_TEST(singleBoxHasNoAttachedEdges) {
  const std::array<wlr_box, 1> boxes{{{0, 0, 640, 480}}};
  const auto edges = computeAttachedEdges(boxes);
  CHECK_EQ(edges.size(), 1U);
  CHECK_EQ(edges[0], static_cast<std::uint32_t>(WLR_EDGE_NONE));
}

UMBRIEL_TEST(horizontalPairAttachesSharedVerticalSeam) {
  const std::array<wlr_box, 2> boxes{{{0, 0, 640, 720}, {640, 0, 640, 720}}};
  const auto edges = computeAttachedEdges(boxes);
  CHECK_EQ(edges[0], static_cast<std::uint32_t>(WLR_EDGE_RIGHT));
  CHECK_EQ(edges[1], static_cast<std::uint32_t>(WLR_EDGE_LEFT));
}

UMBRIEL_TEST(verticalPairAttachesSharedHorizontalSeam) {
  const std::array<wlr_box, 2> boxes{{{0, 0, 1280, 360}, {0, 360, 1280, 360}}};
  const auto edges = computeAttachedEdges(boxes);
  CHECK_EQ(edges[0], static_cast<std::uint32_t>(WLR_EDGE_BOTTOM));
  CHECK_EQ(edges[1], static_cast<std::uint32_t>(WLR_EDGE_TOP));
}

UMBRIEL_TEST(gappedBoxesStayUnattached) {
  const std::array<wlr_box, 2> boxes{{{0, 0, 636, 720}, {644, 0, 636, 720}}};
  const auto edges = computeAttachedEdges(boxes);
  CHECK_EQ(edges[0], static_cast<std::uint32_t>(WLR_EDGE_NONE));
  CHECK_EQ(edges[1], static_cast<std::uint32_t>(WLR_EDGE_NONE));
}

UMBRIEL_TEST(tJunctionAttachesMasterAndStackedChildren) {
  const std::array<wlr_box, 3> boxes{{
      {0, 0, 640, 720},
      {640, 0, 640, 360},
      {640, 360, 640, 360},
  }};
  const auto edges = computeAttachedEdges(boxes);
  CHECK_EQ(edges[0], static_cast<std::uint32_t>(WLR_EDGE_RIGHT));
  CHECK_EQ(edges[1], static_cast<std::uint32_t>(WLR_EDGE_LEFT | WLR_EDGE_BOTTOM));
  CHECK_EQ(edges[2], static_cast<std::uint32_t>(WLR_EDGE_LEFT | WLR_EDGE_TOP));
}

UMBRIEL_TEST(fourWayGridAttachesBothAxes) {
  const std::array<wlr_box, 4> boxes{{
      {0, 0, 640, 360},
      {640, 0, 640, 360},
      {0, 360, 640, 360},
      {640, 360, 640, 360},
  }};
  const auto edges = computeAttachedEdges(boxes);
  CHECK_EQ(edges[0], static_cast<std::uint32_t>(WLR_EDGE_RIGHT | WLR_EDGE_BOTTOM));
  CHECK_EQ(edges[1], static_cast<std::uint32_t>(WLR_EDGE_LEFT | WLR_EDGE_BOTTOM));
  CHECK_EQ(edges[2], static_cast<std::uint32_t>(WLR_EDGE_RIGHT | WLR_EDGE_TOP));
  CHECK_EQ(edges[3], static_cast<std::uint32_t>(WLR_EDGE_LEFT | WLR_EDGE_TOP));
}

UMBRIEL_TEST(cornerOnlyTouchDoesNotAttach) {
  const std::array<wlr_box, 2> boxes{{{0, 0, 640, 360}, {640, 360, 640, 360}}};
  const auto edges = computeAttachedEdges(boxes);
  CHECK_EQ(edges[0], static_cast<std::uint32_t>(WLR_EDGE_NONE));
  CHECK_EQ(edges[1], static_cast<std::uint32_t>(WLR_EDGE_NONE));
}

int main() { return RUN_TESTS(); }
