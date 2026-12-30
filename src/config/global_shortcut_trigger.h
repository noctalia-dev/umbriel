#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <xkbcommon/xkbcommon.h>

namespace umbriel {

  struct GlobalShortcutTrigger {
    uint32_t modifiers = 0;
    xkb_keysym_t keysym = XKB_KEY_NoSymbol;

    bool operator==(const GlobalShortcutTrigger&) const = default;
  };

  std::optional<GlobalShortcutTrigger> parseGlobalShortcutTrigger(std::string_view text);
  // Whether these are only Ctrl, Alt, Shift and Super.
  bool validGlobalShortcutModifiers(uint32_t modifiers);
  // The keysym is a lowercase, non-modifier one, and the modifiers are those a shortcut may hold.
  bool validGlobalShortcutTrigger(const GlobalShortcutTrigger& trigger);
  bool preferredGlobalShortcutAllowed(const GlobalShortcutTrigger& trigger);
  std::string describeGlobalShortcutTrigger(const GlobalShortcutTrigger& trigger);

} // namespace umbriel
