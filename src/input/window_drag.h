#pragma once

#include <cstdint>
#include <optional>

namespace umbriel {

  class Bindings;

  enum class WindowDrag : uint8_t { Move, Resize };

  // The window drag a press of `button` would start with the modifiers held now: a bound one, or the built-in Mod+left
  // and Mod+right.
  std::optional<WindowDrag> windowDragFor(const Bindings& bindings, uint32_t button);
  // Whether some button would start a resize now.
  bool resizeDragReady(const Bindings& bindings);

} // namespace umbriel
