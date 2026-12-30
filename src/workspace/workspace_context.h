#pragma once

#include "core/session_context.h"
#include "focus/desktop.h"
#include "scene/scene_context.h"

#include <functional>

namespace umbriel {

  class FocusManager;
  class PointerHold;
  class Workspace;
  class WorkspaceDisplacement;

  // What workspaces tell and ask of the pointer.
  struct WorkspacePointerHooks {
    // The tiles a held window would drop between moved or went away.
    std::function<void()> dropTargetsChanged;
    std::function<void(const Workspace*)> workspaceGone;
    // The window a client confined the pointer to may no longer be on show.
    std::function<void()> releaseConstraint;
    // Another window may lie under a stationary pointer.
    std::function<void()> sceneChanged;
  };

  // What workspaces, their groups and the scratchpads work with.
  struct WorkspaceContext {
    SceneContext scene;
    SessionContext session;
    Desktop desktop;
    FocusManager& focus;
    const PointerHold& hold;
    WorkspaceDisplacement& displacement;
    WorkspacePointerHooks pointer;

    // Whether the overview presents the desktop. Workspaces outlive it when the compositor is taken apart.
    bool overviewActive() const;
  };

} // namespace umbriel
