#pragma once

#include "config/action_payload.h"
#include "config/keybind_action.h"

#include <cstdint>
#include <optional>
#include <string>
#include <variant>

namespace umbriel {

  enum class WheelDirection {
    None,
    Up,
    Down,
    Left,
    Right,
  };

  struct Keybind {
    // What triggers the bind.
    std::string submap;
    uint32_t modifiers = 0;
    bool useMod = false;
    bool modifierOnly = false;
    bool onRelease = false;
    uint32_t keysym = 0;
    WheelDirection wheel = WheelDirection::None;
    uint32_t mouseButton = 0; // evdev BTN_* code, 0 = not a mouse bind
    bool repeat = true;
    bool allowWhenLocked = false;
    bool allowWhenInhibited = false;
    int cooldownMs = 0;

    // What it does.
    KeybindAction action = KeybindAction::None;
    KeybindPayload payload;
    // Optional layer transition after the primary action is dispatched.
    std::optional<SubmapArg> submapAfter;

    bool operator==(const Keybind&) const = default;
  };

  // Null unless the bind carries that payload alternative.
  template <typename Arg> const Arg* payloadIf(const Keybind& bind) { return std::get_if<Arg>(&bind.payload); }

  inline bool isSubmapResetBind(const Keybind& bind) {
    const auto* arg = payloadIf<SubmapArg>(bind);
    return bind.action == KeybindAction::Submap && arg != nullptr && isSubmapReset(*arg);
  }

  inline bool isScreenshotBind(const Keybind* bind) {
    return bind != nullptr && payloadIf<ScreenshotArg>(*bind) != nullptr;
  }

  inline bool keepsCheatsheet(const Keybind& bind, bool executed = true) {
    return isScreenshotBind(&bind)
        || (executed
            && (bind.action == KeybindAction::CheatsheetToggle
                || bind.action == KeybindAction::CheatsheetOpen
                || bind.action == KeybindAction::CheatsheetClose));
  }

} // namespace umbriel
