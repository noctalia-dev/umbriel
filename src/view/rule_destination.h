#pragma once

#include <cstdint>

namespace umbriel {

  class DesktopOutputs;
  class ScratchpadManager;
  class Workspace;
  class WorkspaceGroup;
  class WorkspaceDisplacement;
  class WorkspaceInventory;
  struct ResolvedWindowRule;

  // Where a window can open.
  struct OpeningDestinations {
    const DesktopOutputs& outputs;
    WorkspaceInventory& workspaces;
    ScratchpadManager& scratchpads;
    WorkspaceDisplacement& displacement;
  };

  // What to do about a named workspace the rule selects while it is not on any output.
  enum class MissingWorkspace : std::uint8_t { Create, Predict };

  // The group the placement rules open a window in, else `fallback`.
  WorkspaceGroup* ruleWorkspaceGroup(
      WorkspaceInventory& inventory, const DesktopOutputs& outputs, const ResolvedWindowRule& rule,
      WorkspaceGroup* fallback, MissingWorkspace missing = MissingWorkspace::Create
  );
  // The workspace of `group` the placement rules select, else its active one. Null without a group.
  Workspace* ruleWorkspace(const WorkspaceInventory& inventory, WorkspaceGroup* group, const ResolvedWindowRule& rule);

} // namespace umbriel
