#include "check.h"
#include "layer/material/outline.h"

#include <array>
#include <span>
#include <utility>

using umbriel::shellMaterial::Body;
using umbriel::shellMaterial::Outline;
using umbriel::shellMaterial::touches;

namespace {
  Body body(double left, double top, double right, double bottom, float radius = 12) {
    return {left, top, right, bottom, {radius, radius, radius, radius}, true};
  }
} // namespace

UMBRIEL_TEST(fittedDockMeetsTheFrameTangentiallyOnEverySide) {
  double width = 640, height = 400;
  std::array bars{body(180, 328, 460, 392)};
  for (int i = 0; i < 4; ++i) {
    const auto outline = Outline::build(bars, {width, height, 8, 4});
    const auto sample = [&](double x, double y) {
      for (int j = 0; j < i; ++j) {
        const double next = (j % 2 ? 640 : 400) - y;
        y = x;
        x = next;
      }
      return outline.distance(x, y);
    };
    CHECK(sample(320, 392) < -12);
    CHECK_NEAR(sample(168, 392), 0, 1e-5);
    CHECK_NEAR(sample(180, 380), 0, 1e-5);
    CHECK_NEAR(sample(178, 390), 12 - std::sqrt(200.0), 1e-5);
    CHECK_NEAR(sample(172, 384), 12 - std::sqrt(32.0), 1e-5);
    CHECK(sample(181, 329) > 0);
    CHECK(sample(462, 390) < 0);
    const auto& b = bars[0];
    bars[0] = body(height - b.bottom, b.left, height - b.top, b.right);
    std::swap(width, height);
  }
}

UMBRIEL_TEST(bareOutputTurnsTowardEmptySpaceWithoutAnOuterStroke) {
  std::array bars{body(60, 80, 140, 120)};
  const auto dock = Outline::build(bars, {200, 120, 0, 0});
  CHECK(dock.distance(61, 81) > 0);
  CHECK(dock.distance(58, 118) < 0);
  CHECK_EQ(dock.distance(48, 120), 0);
  CHECK_EQ(dock.distance(100, 120), -40);
  CHECK_EQ(dock.distance(100, 150), -40);
  CHECK(dock.distance(20, 120) > 0);
  bars[0] = body(0, 80, 200, 120);
  const auto full = Outline::build(bars, {200, 120, 0, 0});
  CHECK_EQ(full.distance(0, 68), 0);
  CHECK(full.distance(2, 78) < 0);
  CHECK(full.distance(8, 72) > 0);
  CHECK(full.distance(198, 78) < 0);
  CHECK(full.distance(0, 120) < -30);
}

UMBRIEL_TEST(asymmetricRadiiAndDisabledConcavityKeepFittedEndsSquare) {
  std::array bars{Body{60, 80, 140, 120, {0, 12, 0, 12}, true}};
  const auto dock = Outline::build(bars, {200, 120, 0, 0});
  CHECK_EQ(dock.distance(61, 81), -1);
  CHECK(dock.distance(139, 81) > 0);
  CHECK(dock.distance(58, 118) < 0);
  CHECK_EQ(dock.distance(142, 118), 2);
  bars[0].concave = false;
  const auto square = Outline::build(bars, {200, 120, 0, 0});
  CHECK_EQ(square.distance(58, 118), 2);
  CHECK(square.distance(139, 81) > 0);
}

UMBRIEL_TEST(contactRequiresMoreThanAPointAndPreservesSubpixelGaps) {
  const auto a = body(10, 40, 60, 80);
  const auto b = body(60, 80, 110, 120);
  CHECK(!touches(a, b));
  CHECK(!touches(a, body(60, 50, 60, 70)));
  CHECK(touches(a, body(60, 50, 100, 70)));
  CHECK(touches(a, body(59, 50, 100, 70)));
  CHECK(touches(a, body(20, 50, 30, 70)));
  const auto diagonal = Outline::build(std::array{a, b}, {160, 160, 0, 0});
  CHECK(diagonal.distance(60, 80) > 4);
  CHECK(diagonal.distance(54, 74) < 0);
  CHECK(diagonal.distance(66, 86) < 0);
  for (double gap : {1.0 / 256, 1.0}) {
    const auto other = body(60 + gap, 40, 110, 80);
    CHECK(!touches(a, other));
    const auto split = Outline::build(std::array{a, other}, {160, 160, 0, 0});
    CHECK_EQ(split.distance(60 + gap / 2, 60), gap / 2);
  }
}

UMBRIEL_TEST(parallelStackAndChainHaveNoInteriorBoundary) {
  const std::array stack{body(20, 20, 100, 40, 0), body(20, 40, 100, 60, 0), body(20, 60, 100, 80, 0)};
  CHECK(touches(stack[0], stack[1]));
  CHECK(touches(stack[1], stack[2]));
  CHECK(!touches(stack[0], stack[2]));
  const auto joined = Outline::build(stack, {120, 100, 0, 0});
  CHECK_EQ(joined.distance(60, 40), -20);
  CHECK_EQ(joined.distance(60, 60), -20);
  const auto split = Outline::build(std::array{stack[0], stack[2]}, {120, 100, 0, 0});
  CHECK_EQ(split.distance(60, 50), 10);
  const auto contained = Outline::build(std::array{body(20, 20, 40, 40, 0), body(20, 20, 100, 80)}, {120, 100, 0, 0});
  CHECK(contained.distance(21, 21) > 0);
  CHECK(contained.distance(40, 40) < -15);
}

UMBRIEL_TEST(tAndLJunctionsUseTheSmallerContributingRadiusEvenOnOverlap) {
  std::array bars{body(20, 20, 120, 60, 10), body(20, 60, 60, 120, 6)};
  for (double top : {60.0, 40.0}) {
    bars[1].top = top;
    const auto joined = Outline::build(bars, {140, 140, 0, 0});
    CHECK_NEAR(joined.distance(61, 61), 6 - std::sqrt(50.0), 1e-5);
    CHECK(joined.distance(62, 62) > 0);
    CHECK(joined.distance(40, 60) < -15);
  }
  bars[1] = body(50, 60, 90, 120, 6);
  const auto tee = Outline::build(bars, {140, 140, 0, 0});
  CHECK(tee.distance(49, 61) < 0);
  CHECK(tee.distance(91, 61) < 0);
  bars[0].concave = false;
  const auto square = Outline::build(bars, {140, 140, 0, 0});
  CHECK_EQ(square.distance(49, 61), 1);
  CHECK(square.distance(70, 60) < -15);
}

UMBRIEL_TEST(frameHoleAndMultipleCutoutsKeepOnlyExposedEdges) {
  const auto frame = Outline::build({}, {320, 200, 8, 12});
  CHECK_EQ(frame.distance(160, 0), -8);
  CHECK_EQ(frame.distance(160, 201), -8);
  CHECK(frame.distance(10, 10) < 0);
  CHECK(frame.distance(16, 16) > 0);
  CHECK_EQ(frame.distance(160, 100), 92);
  const std::array bars{body(100, 8, 112, 192), body(112, 90, 312, 110)};
  const auto split = Outline::build(bars, {320, 200, 8, 12});
  CHECK(split.distance(50, 100) > 0);
  CHECK(split.distance(200, 50) > 0);
  CHECK(split.distance(200, 150) > 0);
  CHECK(split.distance(106, 8) < 0);
  CHECK(split.distance(112, 100) < 0);
  CHECK(split.distance(312, 100) < 0);
  CHECK(Outline::build({}, {16, 100, 12, 12}).distance(8, 50) < -100);
  CHECK(Outline::build({}, {16, 100, 0, 12}).distance(8, 50) > 100);
}

UMBRIEL_TEST(slidingClipsAndFitsAdjacentRadiiToTheVisibleRun) {
  std::array bars{body(40, 96, 120, 136)};
  const auto visible = Outline::build(bars, {160, 100, 0, 0});
  CHECK_NEAR(visible.distance(40, 98), 0, 1e-5);
  CHECK(visible.distance(40, 97) > 0);
  CHECK(visible.distance(40, 99) < 0);
  CHECK_EQ(visible.distance(80, 100), -4);
  bars[0] = body(40, 100, 120, 140);
  CHECK(Outline::build(bars, {160, 100, 0, 0}).distance(80, 100) > 0);
  bars[0] = body(-1e12, 80, 1e12, 120);
  CHECK_EQ(Outline::build(bars, {160, 100, 0, 0}).distance(80, 100), -20);
}

UMBRIEL_TEST(narrowAndOverhangingPanelsOwnTheirShoulders) {
  std::array bodies{body(20, 80, 180, 110, 0), body(60, 40, 140, 80, 10)};
  bodies[0].concave = false;
  const auto narrow = Outline::build(std::span(bodies).first(1), {200, 120, 0, 0}, std::span(bodies).last(1));
  CHECK_NEAR(narrow.distance(59, 79), 10 - std::sqrt(162.0), 1e-5);
  CHECK(narrow.distance(141, 79) < 0);
  CHECK(narrow.distance(100, 80) < -20);
  bodies[0] = body(60, 80, 140, 110, 0);
  bodies[1] = body(20, 40, 180, 80, 10);
  const auto wide = Outline::build(std::span(bodies).first(1), {200, 120, 0, 0}, std::span(bodies).last(1));
  CHECK_NEAR(wide.distance(59, 81), 10 - std::sqrt(162.0), 1e-5);
  CHECK(wide.distance(141, 81) < 0);
  CHECK(wide.distance(100, 80) < -20);
}

UMBRIEL_TEST(facingFlaresRespectDisconnectedBodiesAndObstacles) {
  const std::array left{body(20, 60, 60, 100)}, right{body(64, 60, 104, 100)};
  const auto one = Outline::build(left, {140, 100, 0, 0}, {}, right);
  CHECK_EQ(one.distance(62, 100), 0);
  CHECK(one.distance(63, 99) > 0);
  CHECK(one.distance(80, 80) > 0);
  const auto both = Outline::build(std::array{left[0], right[0]}, {140, 100, 0, 0});
  CHECK(both.distance(62, 99.75) > 0);
  CHECK(both.distance(61, 100) < 0);
  CHECK(both.distance(63, 100) < 0);
}

UMBRIEL_TEST(tileSamplingTracksLocalBendsButNotRemoteChangesToTheSameStrip) {
  const auto frame = Outline::build({}, {640, 400, 8, 12});
  const auto joined = Outline::build(std::array{body(180, 328, 460, 392)}, {640, 400, 8, 12});
  CHECK(frame.local(0, 240, 100, 400) == joined.local(0, 240, 100, 400));
  const auto end = joined.local(130, 300, 220, 420);
  CHECK(end != frame.local(130, 300, 220, 420));
  CHECK_EQ(end.distance(178, 390), joined.distance(178, 390));
  CHECK_EQ(end.distance(169, 384), joined.distance(169, 384));
  CHECK_EQ(end.distance(178, 410), joined.distance(178, 410));
  const auto wider = Outline::build(std::array{body(160, 328, 480, 392)}, {640, 400, 8, 12});
  CHECK(joined.local(230, 300, 400, 400) == wider.local(230, 300, 400, 400));
}

int main() { return RUN_TESTS(); }
