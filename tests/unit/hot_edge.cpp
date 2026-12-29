#include "input/hot_edge.h"

#include "check.h"

using umbriel::HotEdgeAccumulator;
using umbriel::hotEdgeSide;
using umbriel::OutputDirection;

UMBRIEL_TEST(overTravelSelectsTheEdgeItPointsAt) {
  CHECK(hotEdgeSide(-10, 0) == OutputDirection::Left);
  CHECK(hotEdgeSide(10, 0) == OutputDirection::Right);
  CHECK(hotEdgeSide(0, -10) == OutputDirection::Up);
  CHECK(hotEdgeSide(0, 10) == OutputDirection::Down);
  CHECK(hotEdgeSide(9, -3) == OutputDirection::Right);
  CHECK(hotEdgeSide(-3, 9) == OutputDirection::Down);
  CHECK(!hotEdgeSide(0, 0));
}

UMBRIEL_TEST(horizontalTiesCountAsLeftOrRight) {
  CHECK(hotEdgeSide(5, 5) == OutputDirection::Right);
  CHECK(hotEdgeSide(-5, -5) == OutputDirection::Left);
  CHECK(hotEdgeSide(5.5, 5.4) == OutputDirection::Right);
  CHECK(hotEdgeSide(5.4, 5.5) == OutputDirection::Down);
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

UMBRIEL_TEST(accumulatorRestartsWhenTheEdgeChanges) {
  HotEdgeAccumulator accumulator;
  CHECK(!accumulator.push(OutputDirection::Left, 250, 300));
  CHECK(!accumulator.push(OutputDirection::Up, 100, 300));
  CHECK(!accumulator.push(OutputDirection::Left, 100, 300));
  CHECK(accumulator.push(OutputDirection::Left, 200, 300));
}

UMBRIEL_TEST(oneLargeMotionFires) {
  HotEdgeAccumulator accumulator;
  CHECK(accumulator.push(OutputDirection::Right, 1000, 300));
}

int main() { return RUN_TESTS(); }
