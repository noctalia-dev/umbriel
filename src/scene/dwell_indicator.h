#pragma once

namespace umbriel {

  // What the ring around the pointer shows of a dwell click. Both run from 0 to 1.
  struct DwellVisualState {
    float dwellProgress = 0.0F;
    float clickedProgress = 0.0F;
    bool operator==(const DwellVisualState&) const = default;
  };

} // namespace umbriel
