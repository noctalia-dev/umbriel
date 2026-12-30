#pragma once

#include <array>
#include <cstdint>

namespace umbriel {

  // A fresh id for one animation transition, never 0 (reserved for "no transition") and never repeated
  // for the process lifetime. Shared by every transition source, including drag physics.
  uint64_t nextAnimationTransitionId();

  struct AnimationTransition {
    uint64_t id;
    std::array<float, 4> seed;
  };
  // Identity and random seed for native transitions, including directly controlled gestures.
  [[nodiscard]] AnimationTransition beginAnimationTransition();

} // namespace umbriel
