#pragma once

#include <cstdint>

namespace umbriel {

  // Built-in motion of an opening or closing window. `None` applies to windows_in only.
  enum class WindowAnimationStyle : uint8_t { Popin, Zoom, Slide, Fade, None };

} // namespace umbriel
