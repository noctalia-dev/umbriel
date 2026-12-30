#pragma once

#include "config/layout.h"

#include <expected>
#include <span>
#include <string>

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

  // Moves the workspace to `output` and shows it there as the workspace switched to; the output it leaves shows its
  // previous one. Focus is the caller's to reconcile.
  [[nodiscard]] std::expected<void, std::string>
  pullWorkspace(Workspace& workspace, DesktopOutput& output, WorkspaceInventory& workspaces);
  // Moves the workspace to `output`, shows it there and focuses it.
  [[nodiscard]] std::expected<void, std::string>
  sendWorkspace(Workspace& workspace, DesktopOutput& output, WorkspaceInventory& workspaces, FocusManager& focus);

} // namespace umbriel
