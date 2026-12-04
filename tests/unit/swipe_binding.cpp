#include "input/swipe_binding.h"

#include "check.h"

#include <optional>

using umbriel::SwipeAction;
using umbriel::SwipeDirection;
using umbriel::SwipeSlots;

namespace {

  using Gestures = umbriel::Config::Input::Touchpad::Gestures;

  constexpr std::optional<SwipeDirection> kUp = SwipeDirection::Up;
  constexpr std::optional<SwipeDirection> kDown = SwipeDirection::Down;

} // namespace

UMBRIEL_TEST(theLockingTravelPicksThePhysicalDirection) {
  CHECK(umbriel::swipeDirection(20, 5) == SwipeDirection::Right);
  CHECK(umbriel::swipeDirection(-20, 5) == SwipeDirection::Left);
  CHECK(umbriel::swipeDirection(5, 20) == SwipeDirection::Down);
  CHECK(umbriel::swipeDirection(16, -16) == SwipeDirection::Up);
  CHECK_EQ(umbriel::travelAlong(SwipeDirection::Up, 3, -40), 40.0);
  CHECK_EQ(umbriel::travelAlong(SwipeDirection::Right, 7, 1), 7.0);
}

UMBRIEL_TEST(onlyThreeAndFourFingersHaveSlotsAndAllNoneForwards) {
  const Gestures gestures;
  CHECK(umbriel::swipeSlots(gestures, 3) == &gestures.threeFinger);
  CHECK(umbriel::swipeSlots(gestures, 4) == &gestures.fourFinger);
  CHECK(umbriel::swipeSlots(gestures, 5) == nullptr);
  CHECK(!umbriel::forwardsSwipe(gestures.threeFinger));
  CHECK(!umbriel::forwardsSwipe(gestures.fourFinger));
  CHECK(
      umbriel::forwardsSwipe(
          SwipeSlots{
              .up = SwipeAction::None, .down = SwipeAction::None, .left = SwipeAction::None, .right = SwipeAction::None
          }
      )
  );
}

UMBRIEL_TEST(defaultFourFingerSwipeDownClosesEitherMode) {
  const SwipeSlots& slots = Gestures{}.fourFinger;
  CHECK(umbriel::openOverviewDirection(slots, SwipeDirection::Down, false) == kUp);
  CHECK(umbriel::openOverviewDirection(slots, SwipeDirection::Up, false) == kUp);
  CHECK(!umbriel::openOverviewDirection(slots, SwipeDirection::Left, false).has_value());
  CHECK(umbriel::openOverviewDirection(slots, SwipeDirection::Down, true) == kUp);
  CHECK(umbriel::openOverviewDirection(slots, SwipeDirection::Up, true) == kUp);
}

UMBRIEL_TEST(eachModeClosesAgainstTheDirectionThatOpensIt) {
  const SwipeSlots slots{
      .up = SwipeAction::Overview,
      .down = SwipeAction::OverviewSpread,
      .left = SwipeAction::None,
      .right = SwipeAction::None
  };
  CHECK(umbriel::openOverviewDirection(slots, SwipeDirection::Down, false) == kUp);
  CHECK(umbriel::openOverviewDirection(slots, SwipeDirection::Up, false) == kUp);
  CHECK(umbriel::openOverviewDirection(slots, SwipeDirection::Up, true) == kDown);
  CHECK(umbriel::openOverviewDirection(slots, SwipeDirection::Down, true) == kDown);
}

UMBRIEL_TEST(workspaceSlotsLeaveAnOpenOverviewToNavigation) {
  CHECK(!umbriel::openOverviewDirection(Gestures{}.threeFinger, SwipeDirection::Up, false).has_value());
}

int main() { return RUN_TESTS(); }
