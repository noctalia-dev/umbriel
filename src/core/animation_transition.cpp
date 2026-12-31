#include "core/animation_transition.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <sys/random.h>
#include <unistd.h>

namespace umbriel {

  namespace {
    uint64_t mixRandom(uint64_t value) {
      value = (value ^ (value >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
      value = (value ^ (value >> 27)) * UINT64_C(0x94d049bb133111eb);
      return value ^ (value >> 31);
    }

    uint64_t animationRandomSalt() {
      uint64_t salt = 0;
      if (getrandom(&salt, sizeof(salt), GRND_NONBLOCK) != static_cast<ssize_t>(sizeof(salt))) {
        salt = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count())
            ^ static_cast<uint64_t>(getpid())
            ^ reinterpret_cast<uintptr_t>(&salt);
      }
      return mixRandom(salt);
    }
  } // namespace

  uint64_t nextAnimationTransitionId() {
    static std::atomic<uint64_t> nextId{1};
    uint64_t id = nextId.fetch_add(1, std::memory_order_relaxed);
    if (id == 0) {
      id = nextId.fetch_add(1, std::memory_order_relaxed);
    }
    return id;
  }

  AnimationTransition beginAnimationTransition() {
    static const uint64_t salt = animationRandomSalt();
    const uint64_t id = nextAnimationTransitionId();
    AnimationTransition transition{.id = id, .seed = {}};
    for (std::size_t channel = 0; channel < transition.seed.size(); ++channel) {
      const uint64_t value = mixRandom(salt ^ mixRandom(id + UINT64_C(0x9e3779b97f4a7c15) * (channel + 1)));
      transition.seed[channel] = static_cast<float>(value >> 40) * (1.0F / 16777216.0F);
    }
    return transition;
  }

} // namespace umbriel
