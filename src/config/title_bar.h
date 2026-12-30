#pragma once

#include <cstddef>
#include <cstdint>

namespace umbriel {

  enum class TitleBarButtonSide : uint8_t { Left, Right };
  enum class TitleAlign : uint8_t {
    Left,
    Center,
    Right,
  };
  enum class TitleBarButton : uint8_t { Minimize, Maximize, Close };
  inline constexpr size_t kTitleBarButtonCount = 3;

  // Configured button row geometry in logical pixels. A negative `size` derives from the bar height, and a negative
  // `padding` matches the vertical inset.
  struct TitleBarButtonGeometry {
    int size;
    int gap;
    int padding;
  };

} // namespace umbriel
