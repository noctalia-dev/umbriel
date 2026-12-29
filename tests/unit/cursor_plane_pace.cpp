#include "output/cursor_plane_pace.h"

#include "check.h"

#include <cstdint>

using umbriel::cursorPlaneAdvance;
using umbriel::CursorPlaneDamage;
using umbriel::cursorPlaneDamageFor;
using umbriel::CursorPlaneState;

namespace {
  const void* imageToken(std::uintptr_t value) { return reinterpret_cast<const void*>(value); }

  CursorPlaneState cursorAt(double x, double y, std::uintptr_t image = 1) {
    return CursorPlaneState{
        .valid = false,
        .enabled = true,
        .visible = true,
        .x = x,
        .y = y,
        .width = 24,
        .height = 24,
        .hotspot_x = 0,
        .hotspot_y = 0,
        .image = imageToken(image),
    };
  }

  CursorPlaneState hiddenCursor(double x = 0.0, double y = 0.0) {
    CursorPlaneState cursor = cursorAt(x, y);
    cursor.visible = false;
    cursor.image = nullptr;
    return cursor;
  }
} // namespace

UMBRIEL_TEST(firstSampleOnlySeedsTheState) {
  CursorPlaneState state{};
  CursorPlaneState previous{};
  CHECK(!cursorPlaneAdvance(&state, cursorAt(10.0, 10.0), &previous));
  CHECK(!previous.valid);
  CHECK(state.valid);
}

UMBRIEL_TEST(aStationaryCursorIsNeverDamaged) {
  CursorPlaneState state{};
  CursorPlaneState previous{};
  CHECK(!cursorPlaneAdvance(&state, cursorAt(10.0, 10.0), &previous));
  CHECK(!cursorPlaneAdvance(&state, cursorAt(10.0, 10.0), &previous));
}

UMBRIEL_TEST(movingDamagesLeaveAndEnterBoxes) {
  CursorPlaneState state{};
  CursorPlaneState previous{};
  cursorPlaneAdvance(&state, cursorAt(10.0, 10.0), &previous);
  CHECK(cursorPlaneAdvance(&state, cursorAt(200.0, 150.0), &previous));
  const CursorPlaneDamage damage = cursorPlaneDamageFor(&previous, &state);
  CHECK(damage.has_leave);
  CHECK(damage.has_enter);
  CHECK(damage.leave_box.x == 10.0 && damage.leave_box.y == 10.0);
  CHECK(damage.enter_box.x == 200.0 && damage.enter_box.y == 150.0);
}

UMBRIEL_TEST(leavingDamagesTheExitedBox) {
  CursorPlaneState state{};
  CursorPlaneState previous{};
  cursorPlaneAdvance(&state, cursorAt(10.0, 10.0), &previous);
  CHECK(cursorPlaneAdvance(&state, hiddenCursor(), &previous));
  const CursorPlaneDamage damage = cursorPlaneDamageFor(&previous, &state);
  CHECK(damage.has_leave);
  CHECK(!damage.has_enter);
  CHECK(damage.leave_box.x == 10.0 && damage.leave_box.y == 10.0);
}

UMBRIEL_TEST(anImageSwapAtTheSamePlaceIsATransition) {
  CursorPlaneState state{};
  CursorPlaneState previous{};
  cursorPlaneAdvance(&state, cursorAt(10.0, 10.0, 1), &previous);
  CHECK(cursorPlaneAdvance(&state, cursorAt(10.0, 10.0, 2), &previous));
  const CursorPlaneDamage damage = cursorPlaneDamageFor(&previous, &state);
  CHECK(damage.has_enter);
}

UMBRIEL_TEST(aHiddenCursorThatMovesReportsNoBoxes) {
  CursorPlaneState state{};
  CursorPlaneState previous{};
  cursorPlaneAdvance(&state, hiddenCursor(10.0, 10.0), &previous);
  CHECK(cursorPlaneAdvance(&state, hiddenCursor(400.0, 300.0), &previous));
  const CursorPlaneDamage damage = cursorPlaneDamageFor(&previous, &state);
  CHECK(!damage.has_leave);
  CHECK(!damage.has_enter);
}

UMBRIEL_TEST(advanceHandsBackTheReplacedSample) {
  CursorPlaneState state{};
  CursorPlaneState previous{};
  CHECK(!cursorPlaneAdvance(&state, cursorAt(10.0, 10.0), &previous));
  CHECK(!previous.valid);
  CHECK(cursorPlaneAdvance(&state, cursorAt(400.0, 300.0), &previous));
  CHECK(previous.valid);
  CHECK(previous.x == 10.0 && previous.y == 10.0);
}

UMBRIEL_TEST(onlyVisiblePositionChangesCanWaitForContent) {
  auto previous = cursorAt(10, 20);
  auto moved = cursorAt(11, 20);
  CHECK(!cursorPlaneOnlyMoved(previous, moved)); // No prior sample.
  previous.valid = true;
  CHECK(cursorPlaneOnlyMoved(previous, moved));
  CHECK(!cursorPlaneOnlyMoved(previous, previous));
  CHECK(!cursorPlaneOnlyMoved(previous, hiddenCursor(11, 20)));
  CHECK(!cursorPlaneOnlyMoved(previous, cursorAt(11, 20, 2)));
  moved.hotspot_x = 1;
  CHECK(!cursorPlaneOnlyMoved(previous, moved));
  moved.hotspot_x = 0;
  moved.height = 12;
  CHECK(!cursorPlaneOnlyMoved(previous, moved));
  moved.height = 24;
  moved.enabled = false;
  CHECK(!cursorPlaneOnlyMoved(previous, moved));
}

UMBRIEL_TEST(futurePresentationTimestampDoesNotForceAnImmediateCursorFlip) {
  umbriel::VrrCursorPacing pacing;
  pacing.committed(true, 986);
  pacing.committed(true, 998);
  pacing.presented(1000);
  const int delay = pacing.delayMs(999);
  CHECK(delay > 0);
  CHECK_EQ(delay, pacing.delayMs(1000));
  CHECK_EQ(pacing.delayMs(1001), delay - 1);
}

UMBRIEL_TEST(repeatedMotionCannotPostponeTheLastUpdateOnAStalledClient) {
  umbriel::VrrCursorPacing pacing;
  pacing.committed(true, 78);
  pacing.committed(true, 100);
  const int delay = pacing.delayMs(104);
  CHECK(delay > 18 && delay <= 29); // Leave room for a 45 FPS client but bound a stalled frame.
  CHECK_EQ(pacing.delayMs(122), delay - 18);
  CHECK_EQ(pacing.delayMs(104 + delay), 0);
  CHECK_EQ(pacing.delayMs(500), 0);
  pacing.committed(true, 500);
  CHECK_EQ(pacing.delayMs(504), 0);
}

UMBRIEL_TEST(slowContentDoesNotRepeatedlyDelayTheCursorAndFastContentRecovers) {
  umbriel::VrrCursorPacing pacing;
  CHECK_EQ(pacing.delayMs(10), 0);
  for (uint64_t when : {100, 267, 434}) {
    pacing.committed(true, when);
    CHECK_EQ(pacing.delayMs(when + 1), 0);
  }
  // Cursor updates may be accepted before presentation feedback for the preceding game frame.
  pacing.committed(false, 440);
  pacing.presented(441);
  CHECK_EQ(pacing.delayMs(442), 0);
  pacing.committed(true, 448);
  CHECK_EQ(pacing.delayMs(449), 32);
  pacing.committed(false, 450);
  pacing.presented(455);
  CHECK_EQ(pacing.delayMs(456), 25);
  pacing.committed(true, 629);
  CHECK_EQ(pacing.delayMs(630), 0);
}

UMBRIEL_TEST(cadenceToleranceDoesNotExtendTheCursorDeadline) {
  umbriel::VrrCursorPacing pacing;
  pacing.committed(true, 100);
  pacing.committed(true, 140);
  CHECK_EQ(pacing.delayMs(172), 1);
  CHECK_EQ(pacing.delayMs(173), 0);
  pacing.committed(true, 181);
  CHECK_EQ(pacing.delayMs(182), 0);
}

UMBRIEL_TEST(missingPresentationTimeDoesNotEraseOrExtendTheDeadline) {
  umbriel::VrrCursorPacing pacing;
  pacing.committed(true, 100);
  pacing.committed(true, 115);
  pacing.presented(0);
  CHECK_EQ(pacing.delayMs(120), 28);
  CHECK_EQ(pacing.delayMs(148), 0);
}

int main() { return RUN_TESTS(); }
