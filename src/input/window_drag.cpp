#include "input/window_drag.h"

#include "config/config.h"
#include "input/bindings.h"
#include "wlr.h"

#include <algorithm>
#include <array>
#include <linux/input-event-codes.h>

namespace umbriel {

  std::optional<WindowDrag> windowDragFor(const Bindings& bindings, uint32_t button) {
    const uint32_t modifiers = bindings.modifiers() & ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2);
    // Mouse binds need a modifier, so plain motion skips the search.
    if (modifiers == 0) {
      return std::nullopt;
    }
    if (const Keybind* bind = bindings.matchMouse(button, modifiers)) {
      if (bind->action == KeybindAction::WindowMoveDrag) {
        return WindowDrag::Move;
      }
      if (bind->action == KeybindAction::WindowResizeDrag) {
        return WindowDrag::Resize;
      }
    }
    if ((modifiers & config().general.modMask()) == 0) {
      return std::nullopt;
    }
    if (button == BTN_LEFT) {
      return WindowDrag::Move;
    }
    return button == BTN_RIGHT ? std::optional{WindowDrag::Resize} : std::nullopt;
  }

  bool resizeDragReady(const Bindings& bindings) {
    constexpr std::array kBindableButtons{BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, BTN_SIDE, BTN_EXTRA};
    return std::ranges::any_of(kBindableButtons, [&bindings](uint32_t button) {
      return windowDragFor(bindings, button) == WindowDrag::Resize;
    });
  }

} // namespace umbriel
