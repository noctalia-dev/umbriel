#pragma once

#include "config/keybind.h"

#include <cstdint>
#include <string_view>

namespace umbriel {

  // Evdev BTN_* code for a canonical mouse button name such as "MouseBack", or 0 when the name is not one. Matching is
  // case-insensitive.
  uint32_t mouseButtonFromName(std::string_view name);

  // Canonical name for an evdev BTN_* code, or nullptr for a button Umbriel does not name.
  const char* mouseButtonName(uint32_t button);

  // The BTN_* code binds store for a pressed button. Mice report their thumb buttons as either BTN_SIDE/BTN_EXTRA or
  // BTN_BACK/BTN_FORWARD; both pairs map to BTN_SIDE/BTN_EXTRA.
  uint32_t canonicalMouseButton(uint32_t button);

  // Parse a chord such as "Mod+Shift+h", "Ctrl+Alt+Delete", "Mod+WheelUp", "Mod+MouseBack", or "submap[resize],Escape".
  // Only the trigger fields are written; the action is set separately by parseAction. Returns false and leaves `output`
  // default-constructed on any malformed input.
  bool parseChord(std::string_view chord, Keybind& output);

} // namespace umbriel
