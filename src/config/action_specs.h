#pragma once

#include "config/action_args.h"
#include "config/keybind_action.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace umbriel {

  // How help, the action reference and the cheatsheet group actions, in the order they list the groups.
  enum class ActionGroup : uint8_t {
    Apps,
    Screencasting,
    Screenshots,
    Focus,
    MoveSize,
    Windows,
    Scratchpad,
    Workspaces,
    Overview,
    System,
  };
  std::span<const ActionGroup> actionGroups();
  // Plain text, not markup: the caller escapes it for pango.
  std::string_view actionGroupTitle(ActionGroup group);

  struct ActionSpec {
    std::string_view name; // e.g. "spawn", "workspace-switch", "window-close"
    // One line, no trailing period. `umbriel msg --help` and docs/user/actions.md render it verbatim, and a unit test
    // fails when the doc table and this table disagree.
    std::string_view summary;
    KeybindAction action = KeybindAction::None;
    ActionGroup group = ActionGroup::System;
    ActionArgKind argKind = ActionArgKind::None;

    // The name with its argument syntax.
    std::string usage() const;
  };

  // Every action, sorted by name.
  std::span<const ActionSpec> actionSpecs();
  // The spec with exactly this name, or null.
  const ActionSpec* findActionSpec(std::string_view name);
  // Null only for `None` and `Count`.
  const ActionSpec* findActionSpec(KeybindAction action);

} // namespace umbriel
