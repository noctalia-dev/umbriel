#pragma once

#include "config/action_specs.h"
#include "config/keybind.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace umbriel {

  struct [[nodiscard]] ActionParseResult {
    const ActionSpec* spec = nullptr; // Set for a recognized name even when its arguments are invalid.
    bool success = false;

    explicit operator bool() const { return success; }
  };

  // Parse a config action string such as "window-close", "spawn foot -e htop", "window-set-primary-extent 0.5",
  // "workspace-switch --index 2 --output DP-1", or "workspace-switch 2", writing the action and its payload into
  // `output` without touching the trigger fields. Words split like a shell (see splitActionString). Both `spawn` and
  // `spawn-floating` keep the raw rest of the string as their command.
  ActionParseResult parseAction(std::string_view value, Keybind& output);

  // The same grammar over words that are already split, as `umbriel msg` receives them. `words[0]` is the action name;
  // a `spawn` command is the remaining words joined with spaces.
  ActionParseResult parseActionWords(std::span<const std::string> words, Keybind& output);

  // Splits a config action string into words: whitespace separates words outside quotes, '…' is literal, "…" honours
  // \" and \\, and a backslash outside quotes escapes the next character. Adjacent pieces join into one word.
  // An unterminated quote or trailing backslash returns false and leaves the completed words for diagnostics.
  [[nodiscard]] bool splitActionString(std::string_view text, std::vector<std::string>& words);

} // namespace umbriel
