#pragma once

#include "core/easing.h"

#include <array>
#include <cstddef>

namespace umbriel {

  // Logical layout geometry must remain between its endpoints and advance in one direction. Curves that reverse or
  // overshoot are projected onto cumulative travel, so their timing remains visible for the full configured duration
  // without letting tiled boxes cross a protected boundary. Already bounded monotonic curves are evaluated directly.
  class MonotonicEasing {
  public:
    MonotonicEasing();
    explicit MonotonicEasing(const AnimationCurve& curve);

    void reset(const AnimationCurve& curve);
    double value(double linearProgress) const;

  private:
    static constexpr std::size_t kSampleCount = 512;

    AnimationCurve m_curve{.easing = Easing::Linear};
    std::array<double, kSampleCount + 1> m_progress{};
    bool m_direct = true;
  };

} // namespace umbriel
