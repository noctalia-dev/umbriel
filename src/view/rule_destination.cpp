#include "view/rule_destination.h"

#include "config/config.h"
#include "config/resolve_workspaces.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <variant>

namespace umbriel {

  WorkspaceGroup* ruleWorkspaceGroup(
      WorkspaceInventory& inventory, const DesktopOutputs& outputs, const ResolvedWindowRule& rule,
      WorkspaceGroup* fallback, MissingWorkspace missing
  ) {
    if (rule.defaultWorkspace) {
      if (const auto* name = std::get_if<WorkspaceName>(&*rule.defaultWorkspace)) {
        if (Workspace* existing = inventory.findByName(name->value); existing != nullptr && existing->attached()) {
          return existing->onPoweredOutput() ? existing->group() : fallback;
        }
        DesktopOutput* preferred = fallback != nullptr ? fallback->output() : outputs.preferred();
        if (rule.defaultOutput) {
          if (DesktopOutput* explicitOut = outputs.named(*rule.defaultOutput)) {
            preferred = explicitOut;
          }
        }
        if (const auto plan = inventory.planCreation(name->value, false, preferred)) {
          if (missing == MissingWorkspace::Predict) {
            return inventory.groupOn(plan->targetOutput);
          }
          if (const auto materialized = inventory.materialize(*plan); materialized && (*materialized)->attached()) {
            return (*materialized)->group();
          }
        }
        if (rule.defaultOutput) {
          if (DesktopOutput* output = outputs.named(*rule.defaultOutput); output != nullptr) {
            return inventory.groupOn(output);
          }
        }
        return fallback;
      }
    }
    DesktopOutput* targetOutput = nullptr;
    if (rule.defaultOutput) {
      targetOutput = outputs.named(*rule.defaultOutput);
    } else if (rule.defaultWorkspace) {
      const OutputRule* owner = nullptr;
      if (const auto* position = std::get_if<WorkspaceIndex>(&*rule.defaultWorkspace)) {
        owner = uniqueFixedWorkspaceOwner(config(), position->value - 1);
      }
      if (owner != nullptr) {
        targetOutput = outputs.named(owner->name);
      }
    }
    WorkspaceGroup* targetGroup = inventory.groupOn(targetOutput);
    return targetGroup != nullptr ? targetGroup : fallback;
  }

  Workspace* ruleWorkspace(const WorkspaceInventory& inventory, WorkspaceGroup* group, const ResolvedWindowRule& rule) {
    if (group == nullptr) {
      return nullptr;
    }
    Workspace* target = group->active();
    if (rule.defaultWorkspace) {
      Workspace* ruleTarget = nullptr;
      if (const auto* position = std::get_if<WorkspaceIndex>(&*rule.defaultWorkspace)) {
        ruleTarget = group->workspaceAtClamped(position->value - 1);
      } else if (const auto* name = std::get_if<WorkspaceName>(&*rule.defaultWorkspace)) {
        if (Workspace* existing = inventory.findByName(name->value);
            existing != nullptr && existing->group() == group) {
          ruleTarget = existing;
        }
      }
      if (ruleTarget != nullptr) {
        target = ruleTarget;
      }
    }
    return target;
  }

} // namespace umbriel
