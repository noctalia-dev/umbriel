#include "config/global_shortcuts.h"

#include "config/keybind_parse.h"

#include <nlohmann/json.hpp>
#include <set>

namespace umbriel {

  bool validGlobalShortcutText(std::string_view value, size_t maxBytes) {
    if (value.size() > maxBytes || value.contains('\0')) {
      return false;
    }
    try {
      nlohmann::json(value).dump();
    } catch (const nlohmann::json::exception&) {
      return false;
    }
    return true;
  }

  bool validGlobalShortcutId(std::string_view value) { return !value.empty() && validGlobalShortcutText(value, 256); }

  std::optional<GlobalShortcutTrigger> parseGlobalShortcutOverride(std::string_view chord, uint32_t modKey) {
    Keybind bind;
    if (!validGlobalShortcutText(chord, 256)
        || !validGlobalShortcutModifiers(modKey)
        || !parseChord(chord, bind)
        || bind.modifierOnly
        || bind.mouseButton != 0
        || bind.wheel != WheelDirection::None
        || !bind.submap.empty()
        || (bind.useMod && modKey == 0)) {
      return std::nullopt;
    }
    const GlobalShortcutTrigger trigger{bind.modifiers | (bind.useMod ? modKey : 0), bind.keysym};
    return validGlobalShortcutTrigger(trigger) ? std::optional{trigger} : std::nullopt;
  }

  bool validGlobalShortcutList(std::span<const GlobalShortcut> shortcuts, bool boundOnly, size_t maxCount) {
    if (shortcuts.size() > maxCount) {
      return false;
    }
    std::set<std::string_view> ids;
    for (const auto& shortcut : shortcuts) {
      if (!validGlobalShortcutId(shortcut.id)
          || !validGlobalShortcutText(shortcut.description, 1024)
          || (boundOnly && !shortcut.trigger)
          || (shortcut.trigger && !validGlobalShortcutTrigger(*shortcut.trigger))
          || !ids.insert(shortcut.id).second) {
        return false;
      }
    }
    return true;
  }

} // namespace umbriel
