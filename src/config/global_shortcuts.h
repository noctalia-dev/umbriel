#pragma once

#include "config/global_shortcut_trigger.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace umbriel {

  inline constexpr size_t kMaxGlobalShortcuts = 128;

  struct GlobalShortcut {
    std::string id;
    std::string description;
    std::optional<GlobalShortcutTrigger> trigger;
    bool operator==(const GlobalShortcut&) const = default;
  };

  // Configured chords, by application and shortcut ID.
  using GlobalShortcutOverrides = std::map<std::string, std::map<std::string, std::string>>;

  // Valid UTF-8 of at most `maxBytes`, without NUL.
  bool validGlobalShortcutText(std::string_view value, size_t maxBytes);
  bool validGlobalShortcutId(std::string_view value);
  // An empty override disables the shortcut and is handled separately by callers.
  std::optional<GlobalShortcutTrigger> parseGlobalShortcutOverride(std::string_view chord, uint32_t modKey);
  bool validGlobalShortcutList(
      std::span<const GlobalShortcut> shortcuts, bool boundOnly = false, size_t maxCount = kMaxGlobalShortcuts
  );

  enum class GlobalShortcutSource : uint8_t { None, Config, Stored, Preferred };
  enum class GlobalShortcutConflict : uint8_t { None, Unassigned, Disabled, Reserved, InUse };

  struct GlobalShortcutRegistration {
    std::string id;
    std::string description;
    std::optional<GlobalShortcutTrigger> candidate;
    std::optional<GlobalShortcutTrigger> trigger;
    GlobalShortcutSource source = GlobalShortcutSource::None;
    GlobalShortcutConflict conflict = GlobalShortcutConflict::Unassigned;
    bool operator==(const GlobalShortcutRegistration&) const = default;
  };

} // namespace umbriel
