#pragma once

#include "config/layout.h"

#include <expected>
#include <span>
#include <string>
#include <string_view>

namespace umbriel {

  class DesktopOutput;
  class FocusManager;
  class Workspace;
  class WorkspaceGroup;
  class WorkspaceInventory;

  // Which workspace a step or a return reaches, and moving workspaces between outputs. A step is negative towards the
  // first workspace.

  // The workspace one step from `workspace` among those of its output, wrapping around the ends when the output enables
  // cyclic workspaces. A scratchpad has no place there, so its steps start from the workspace it covers. Null when the
  // step leads nowhere. Every adjacent switch and move resolves its target here so they cannot disagree at the ends;
  // the rule is read per call, so a reload applies at once.
  Workspace* steppedWorkspace(const Workspace& workspace, int step);
  // The workspace beside `workspace` on its output, without wrapping. Null at the ends and for the one on show.
  Workspace* workspaceBeside(const Workspace& workspace, int step);
  // The next workspace a switch from the active one stops at, passing empty ones over when `skip_empty` is on.
  Workspace* nextWorkspaceToShow(const WorkspaceGroup& group, int step);
  // The workspace shown before `current`: on any output, else on its own.
  Workspace* previouslyShownWorkspace(const Workspace& current, WorkspaceInventory& workspaces);

  // The mode after `current` in `cycle`, or its first one when `current` is outside it or its last. An empty cycle
  // means every mode.
  LayoutMode nextLayoutMode(std::span<const LayoutMode> cycle, LayoutMode current);

  struct PulledWorkspace {
    Workspace* workspace = nullptr;
    // It came from another output and is on show already. Otherwise it was on this one, and may not be on show.
    bool moved = false;
  };
  // Brings the workspace called `name` to `output`, creating it when it is declared or `create` is set. One that came
  // from another output is shown as the workspace switched to, and the output it leaves shows its previous one. A
  // failure leaves everything as it was. Focus is the caller's to reconcile.
  [[nodiscard]] std::expected<PulledWorkspace, std::string>
  pullWorkspace(std::string_view name, bool create, DesktopOutput& output, WorkspaceInventory& workspaces);
  // Moves the workspace to `output`, shows it there and focuses it.
  [[nodiscard]] std::expected<void, std::string>
  sendWorkspace(Workspace& workspace, DesktopOutput& output, WorkspaceInventory& workspaces, FocusManager& focus);

} // namespace umbriel
