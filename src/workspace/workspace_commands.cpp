#include "workspace/workspace_commands.h"

#include "config/config.h"
#include "config/resolve_outputs.h"
#include "focus/focus_manager.h"
#include "scene/desktop_output.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <iterator>
#include <utility>

namespace umbriel {

  namespace {
    // The place `step` leads to, or null when it leaves the inventory.
    Workspace* stepFrom(const WorkspaceGroup& group, size_t index, int step) {
      const auto count = static_cast<long long>(group.workspaceCount());
      const long long target = static_cast<long long>(index) + step;
      if (target >= 0 && target < count) {
        return group.workspaceAt(static_cast<size_t>(target));
      }
      const DesktopOutput* output = group.output();
      const OutputRule* rule = output != nullptr ? findOutputRule(config(), output->identity()) : nullptr;
      if (count == 0 || rule == nullptr || !rule->cyclicWorkspaces) {
        return nullptr;
      }
      return group.workspaceAt(step < 0 ? static_cast<size_t>(count - 1) : 0);
    }
  } // namespace

  Workspace* steppedWorkspace(const Workspace& workspace, int step) {
    const WorkspaceGroup* group = workspace.group();
    const Workspace* origin = workspace.scratchpad() && group != nullptr ? group->active() : &workspace;
    if (group == nullptr || origin == nullptr) {
      return nullptr;
    }
    Workspace* target = stepFrom(*group, origin->index(), step);
    return target != origin ? target : nullptr;
  }

  Workspace* workspaceBeside(const Workspace& workspace, int step) {
    const WorkspaceGroup* group = workspace.group();
    if (group == nullptr || (step < 0 && workspace.index() == 0)) {
      return nullptr;
    }
    Workspace* target = group->workspaceAt(workspace.index() + static_cast<size_t>(step));
    return target != group->active() ? target : nullptr;
  }

  Workspace* nextWorkspaceToShow(const WorkspaceGroup& group, int step) {
    Workspace* target = group.active();
    for (size_t visited = 0; target != nullptr && visited < group.workspaceCount(); ++visited) {
      target = stepFrom(group, target->index(), step);
      if (target == group.active()) {
        return nullptr;
      }
      if (target != nullptr && (!config().workspaces.skipEmpty || target->hasViews())) {
        return target;
      }
    }
    return nullptr;
  }

  Workspace* previouslyShownWorkspace(const Workspace& current, WorkspaceInventory& workspaces) {
    workspaces.syncFocused();
    if (Workspace* last = workspaces.lastFocused(); last != nullptr && last != &current && last->attached()) {
      return last;
    }
    Workspace* previous = current.group() != nullptr ? current.group()->previous() : nullptr;
    return previous != &current ? previous : nullptr;
  }

  LayoutMode nextLayoutMode(std::span<const LayoutMode> cycle, LayoutMode current) {
    static constexpr std::array kEveryMode{
        LayoutMode::Scrolling, LayoutMode::Dwindle, LayoutMode::Master, LayoutMode::Stacking
    };
    if (cycle.empty()) {
      cycle = kEveryMode;
    }
    const auto at = std::ranges::find(cycle, current);
    return at == cycle.end() || std::next(at) == cycle.end() ? cycle.front() : *std::next(at);
  }

  std::expected<PulledWorkspace, std::string>
  pullWorkspace(std::string_view name, bool create, DesktopOutput& output, WorkspaceInventory& workspaces) {
    WorkspaceGroup& here = *workspaces.groupOn(&output);
    Workspace* workspace = workspaces.findByName(name);
    if (workspace == nullptr || !workspace->attached()) {
      const auto plan = workspaces.planCreation(name, create, &output);
      if (!plan) {
        return std::unexpected(plan.error());
      }
      // The plan falls back to another output when this one is full, and the workspace could not come here from there.
      if (!here.hasCapacity()) {
        return std::unexpected("output workspace limit reached");
      }
      const auto created = workspaces.materialize(*plan);
      if (!created) {
        return std::unexpected(created.error());
      }
      workspace = *created;
    }
    if (workspace->group() == &here) {
      return PulledWorkspace{.workspace = workspace};
    }
    std::string error;
    workspaces.syncFocused();
    if (!workspaces.transfer(*workspace, here, WorkspaceTransfer::Move, &error)) {
      return std::unexpected(std::move(error));
    }
    workspaces.recordFocused(workspace);
    return PulledWorkspace{.workspace = workspace, .moved = true};
  }

  std::expected<void, std::string>
  sendWorkspace(Workspace& workspace, DesktopOutput& output, WorkspaceInventory& workspaces, FocusManager& focus) {
    std::string error;
    if (!workspaces.transfer(workspace, *workspaces.groupOn(&output), WorkspaceTransfer::Move, &error)) {
      return std::unexpected(std::move(error));
    }
    if (View* focused = workspace.focusedView()) {
      focus.focusView(focused, FocusReason::Directional);
    } else {
      focus.refocusExplicit(&output);
    }
    return {};
  }

} // namespace umbriel
