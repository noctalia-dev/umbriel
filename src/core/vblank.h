#pragma once

#include <cstdint>

namespace umbriel {

  // The latest vblank at or before `nowNs` on the cadence of the last presentation: evenly spaced per output, yet
  // never ahead of now. Projecting forward to the next vblank instead would put a slow output's instant up to a whole
  // period ahead of a fast one's; outputs share one animation state, so the fast output would then repeat frames.
  // 0 when nothing predicts it (no presentation yet, no fixed refresh, or a presentation more than a refresh ahead), so
  // the caller uses now.
  inline uint64_t latestVblankNs(uint64_t nowNs, uint64_t lastPresentNs, uint64_t refreshNs) {
    if (lastPresentNs == 0 || refreshNs == 0) {
      return 0;
    }
    if (lastPresentNs >= nowNs) {
      // Drivers can stamp presentations from a clock ahead of CLOCK_MONOTONIC, which would end an animation on its
      // second tick (latestVblankIgnoresAPresentationClockRunningAhead).
      return lastPresentNs - nowNs <= refreshNs ? lastPresentNs : 0;
    }
    return lastPresentNs + (nowNs - lastPresentNs) / refreshNs * refreshNs;
  }

} // namespace umbriel
