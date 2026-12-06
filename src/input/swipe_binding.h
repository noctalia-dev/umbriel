#pragma once

#include "config/config.h"

#include <cmath>
#include <cstdint>
#include <optional>

namespace umbriel {

  // Physical direction a touchpad swipe locked to.
  enum class SwipeDirection : uint8_t { Up, Down, Left, Right };

  using SwipeSlots = Config::Input::Touchpad::SwipeDirections;

  // Slots configured for `fingers`, null for finger counts without slots: those swipes belong to the client.
  inline const SwipeSlots* swipeSlots(const Config::Input::Touchpad::Gestures& gestures, uint32_t fingers) {
    if (fingers == 3) {
      return &gestures.threeFinger;
    }
    if (fingers == 4) {
      return &gestures.fourFinger;
    }
    return nullptr;
  }

  // Ties resolve to vertical travel. Positive dy is downward.
  inline SwipeDirection swipeDirection(double dx, double dy) {
    if (std::abs(dx) > std::abs(dy)) {
      return dx > 0 ? SwipeDirection::Right : SwipeDirection::Left;
    }
    return dy > 0 ? SwipeDirection::Down : SwipeDirection::Up;
  }

  inline SwipeDirection opposite(SwipeDirection direction) {
    switch (direction) {
    case SwipeDirection::Up:
      return SwipeDirection::Down;
    case SwipeDirection::Down:
      return SwipeDirection::Up;
    case SwipeDirection::Left:
      return SwipeDirection::Right;
    case SwipeDirection::Right:
      return SwipeDirection::Left;
    }
    return direction;
  }

  inline SwipeAction swipeAction(const SwipeSlots& slots, SwipeDirection direction) {
    switch (direction) {
    case SwipeDirection::Up:
      return slots.up;
    case SwipeDirection::Down:
      return slots.down;
    case SwipeDirection::Left:
      return slots.left;
    case SwipeDirection::Right:
      return slots.right;
    }
    return SwipeAction::None;
  }

  // Finger travel along `direction`, positive when the fingers move that way.
  inline double travelAlong(SwipeDirection direction, double dx, double dy) {
    switch (direction) {
    case SwipeDirection::Up:
      return -dy;
    case SwipeDirection::Down:
      return dy;
    case SwipeDirection::Left:
      return -dx;
    case SwipeDirection::Right:
      return dx;
    }
    return 0.0;
  }

  // Every direction is unbound: the swipe belongs to the focused client.
  inline bool forwardsSwipe(const SwipeSlots& slots) {
    return slots.up == SwipeAction::None
        && slots.down == SwipeAction::None
        && slots.left == SwipeAction::None
        && slots.right == SwipeAction::None;
  }

  // With the overview open in the spread mode or not, the direction whose travel raises its progress, so travel the
  // other way closes it. The slots of the open mode win over those of the other mode; nullopt when no overview slot is
  // involved.
  inline std::optional<SwipeDirection>
  openOverviewDirection(const SwipeSlots& slots, SwipeDirection direction, bool spread) {
    const SwipeAction open = spread ? SwipeAction::OverviewSpread : SwipeAction::Overview;
    const auto overview = [](SwipeAction action) {
      return action == SwipeAction::Overview || action == SwipeAction::OverviewSpread;
    };
    const SwipeDirection back = opposite(direction);
    if (swipeAction(slots, back) == open) {
      return back;
    }
    if (swipeAction(slots, direction) == open) {
      return direction;
    }
    if (overview(swipeAction(slots, back))) {
      return back;
    }
    if (overview(swipeAction(slots, direction))) {
      return direction;
    }
    return std::nullopt;
  }

} // namespace umbriel
