#include "input/hot_edge.h"

#include "check.h"

using umbriel::HotEdgeAccumulator;
using umbriel::hotEdgeSide;
using umbriel::OutputDirection;

UMBRIEL_TEST(overTravelSelectsTheEdgeItPointsAt) {
  CHECK(hotEdgeSide(-10, 0, -10, 0) == OutputDirection::Left);
  CHECK(hotEdgeSide(10, 0, 10, 0) == OutputDirection::Right);
  CHECK(hotEdgeSide(0, -10, 0, -10) == OutputDirection::Up);
  CHECK(hotEdgeSide(0, 10, 0, 10) == OutputDirection::Down);
  CHECK(hotEdgeSide(20, -3, 9, 0) == OutputDirection::Right);
  CHECK(hotEdgeSide(-3, 20, 0, 9) == OutputDirection::Down);
  CHECK(!hotEdgeSide(0, 0, 0, 0));
  CHECK(!hotEdgeSide(-10, 0, 0, 0));
}

UMBRIEL_TEST(horizontalTiesCountAsLeftOrRight) {
  CHECK(hotEdgeSide(5, 5, 5, 5) == OutputDirection::Right);
  CHECK(hotEdgeSide(-5, -5, -5, -5) == OutputDirection::Left);
  CHECK(hotEdgeSide(5.5, 5.4, 5.5, 5.4) == OutputDirection::Right);
  CHECK(hotEdgeSide(5.4, 5.5, 5.4, 5.5) == OutputDirection::Down);
}

UMBRIEL_TEST(offAxisMotionSelectsNothing) {
  // Away from a corner only the horizontal part is clamped, however steep the motion is.
  CHECK(!hotEdgeSide(-30, -40, -30, 0));
  CHECK(!hotEdgeSide(30, 40, 30, 0));
  CHECK(!hotEdgeSide(-40, -30, 0, -30));
  // In a corner both parts are clamped and the dominant one decides.
  CHECK(hotEdgeSide(-30, -40, -30, -40) == OutputDirection::Up);
  CHECK(hotEdgeSide(-40, -30, -40, -30) == OutputDirection::Left);
}

UMBRIEL_TEST(accumulatorFiresOncePerExcursion) {
  HotEdgeAccumulator accumulator;
  CHECK(!accumulator.push(OutputDirection::Left, 100, 300));
  CHECK(!accumulator.push(OutputDirection::Left, 199, 300));
  CHECK(accumulator.push(OutputDirection::Left, 1, 300));
  CHECK(!accumulator.push(OutputDirection::Left, 500, 300));
  accumulator.reset();
  CHECK(!accumulator.push(OutputDirection::Left, 299, 300));
  CHECK(accumulator.push(OutputDirection::Left, 1, 300));
}

UMBRIEL_TEST(edgesCountSeparately) {
  HotEdgeAccumulator accumulator;
  CHECK(!accumulator.push(OutputDirection::Left, 250, 300));
  CHECK(!accumulator.push(OutputDirection::Up, 100, 300));
  CHECK(accumulator.push(OutputDirection::Left, 50, 300));
  CHECK(!accumulator.push(OutputDirection::Up, 100, 300));
  CHECK(!accumulator.push(OutputDirection::Left, 500, 300));
  CHECK(accumulator.push(OutputDirection::Up, 100, 300));
  accumulator.reset(OutputDirection::Left);
  CHECK(accumulator.push(OutputDirection::Left, 300, 300));
  CHECK(!accumulator.push(OutputDirection::Up, 300, 300));
}

UMBRIEL_TEST(motionAlongTheEdgeKeepsTheTotalAndTheLatch) {
  HotEdgeAccumulator accumulator;
  CHECK(!accumulator.push(OutputDirection::Left, 200, 300));
  accumulator.release(0, 5, 0, 0);
  CHECK(accumulator.push(OutputDirection::Left, 100, 300));
  accumulator.release(0, -5, 0, 0);
  accumulator.release(-30, -40, -30, 0);
  CHECK(!accumulator.push(OutputDirection::Left, 400, 300));
}

UMBRIEL_TEST(leavingTheEdgeRearmsIt) {
  HotEdgeAccumulator accumulator;
  CHECK(accumulator.push(OutputDirection::Left, 300, 300));
  accumulator.release(1, 0, 0, 0);
  CHECK(!accumulator.push(OutputDirection::Left, 299, 300));
  CHECK(accumulator.push(OutputDirection::Left, 1, 300));

  // A push against the opposite edge left this one too, and a warp may have carried the pointer off it unseen.
  accumulator.release(10, 0, 10, 0);
  CHECK(accumulator.push(OutputDirection::Left, 300, 300));
  accumulator.release(-10, 0, 0, 0);
  CHECK(accumulator.push(OutputDirection::Left, 300, 300));
}

UMBRIEL_TEST(leavingOneAxisKeepsTheOther) {
  HotEdgeAccumulator accumulator;
  CHECK(accumulator.push(OutputDirection::Left, 300, 300));
  CHECK(accumulator.push(OutputDirection::Up, 300, 300));
  accumulator.release(0, 5, 0, 0);
  CHECK(!accumulator.push(OutputDirection::Left, 300, 300));
  CHECK(accumulator.push(OutputDirection::Up, 300, 300));
}

UMBRIEL_TEST(oneLargeMotionFires) {
  HotEdgeAccumulator accumulator;
  CHECK(accumulator.push(OutputDirection::Right, 1000, 300));
}

int main() { return RUN_TESTS(); }
