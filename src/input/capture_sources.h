#pragma once

#include "input/input_capture_geometry.h"

#include <cstdint>
#include <vector>

struct wlr_keyboard;

namespace umbriel {

  // What there is to capture: the physical keyboards, and the desktop whose edges barriers sit on.
  struct CaptureSources {
    std::vector<wlr_keyboard*> keyboards;
    std::vector<InputCaptureZone> zones;
    // Names the current zones. Barriers for older ones are refused.
    uint32_t zoneSet = 1;
  };

  // The input a session asked for, as the protocol's bits.
  inline constexpr uint32_t kCaptureKeyboard = 1;
  inline constexpr uint32_t kCapturePointer = 2;

} // namespace umbriel
