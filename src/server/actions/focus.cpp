#include "input/cursor.h"
#include "server/actions/handlers.h"
#include "server/actions/navigation.h"
#include "server/actions/targets.h"
#include "server/server.h"
#include "view/view.h"
#include "workspace/window_focus.h"
#include "workspace/workspace.h"
#include "workspace/workspace_commands.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

namespace umbriel::actions {

  namespace {
    View* neighbor(Server& server, Workspace* workspace, wlr_direction direction) {
      return workspace != nullptr
          ? windowTowards(
                *workspace, direction,
                {.recent = server.registry(), .overview = *server.overview(), .hold = server.pointerHold()}
            )
          : nullptr;
    }

    // Focuses `view`. False when a search found none.
    bool focus(Server& server, View* view) {
      if (view == nullptr) {
        return false;
      }
      server.navigation().focusWindow(*view);
      return true;
    }

    bool focusById(Server& server, const Keybind& bind, std::string* error, Navigation::Pointer pointer) {
      const auto* arg = payloadIf<WindowIdArg>(bind);
      if (arg == nullptr || arg->id.empty()) {
        return decline(
            error,
            pointer == Navigation::Pointer::Warps ? "window-focus-warp requires a window id"
                                                  : "window-focus requires a window id"
        );
      }
      const auto target = server.targets().placement(arg->id);
      if (!target) {
        return decline(error, target.error());
      }
      server.navigation().revealWindow(**target);
      server.navigation().activateWindow(**target, pointer);
      return true;
    }
  } // namespace

  bool focusTowards(Server& server, const Keybind& bind, std::string* error, wlr_direction direction) {
    // The wheel scrolls the strip under a dragged tile, whose window keeps the focus.
    if (isHorizontal(direction)
        && bind.wheel != WheelDirection::None
        && server.cursor()->grab().isDraggingIntoLayout()) {
      return scrollLayout(server, bind, error, stepOf(direction));
    }
    Workspace* workspace = server.targets().focusWorkspace(bind);
    if (workspace == nullptr) {
      return reject(error, "no active workspace");
    }
    return focus(server, neighbor(server, workspace, direction))
        || reject(error, "no focusable window in that direction");
  }

  bool focusTowardsOrOutput(Server& server, const Keybind& bind, std::string* error, wlr_direction direction) {
    Workspace* workspace = server.targets().focusWorkspace(bind);
    if (focus(server, neighbor(server, workspace, direction))) {
      return true;
    }
    DesktopOutput* from = workspace != nullptr && !workspace->scratchpad() && workspace->attached()
        ? workspace->group()->output()
        : server.desktopOutputs().preferred();
    const auto output = server.targets().outputTowards(direction, from);
    if (!output) {
      return reject(error, output.error());
    }
    server.navigation().focusOutput(**output);
    return true;
  }

  bool focusTowardsOrWorkspace(Server& server, const Keybind& bind, std::string* /*error*/, wlr_direction direction) {
    Workspace* workspace = server.targets().focusWorkspace(bind);
    if (focus(server, neighbor(server, workspace, direction))) {
      return true;
    }
    // A detached scratchpad has no layout neighbor, so its steps start from the workspace it covers.
    if (workspace == nullptr || workspace->scratchpad()) {
      workspace = server.workspaceInventory().active();
    }
    if (Workspace* target = workspace != nullptr ? workspaceBeside(*workspace, stepOf(direction)) : nullptr) {
      WorkspaceGroup* group = target->group();
      group->select(target);
      server.navigation().pointerToWindow(group->active() != nullptr ? group->active()->focusedView() : nullptr);
    }
    return true;
  }

  bool focusInCycle(Server& server, const Keybind& bind, std::string* /*error*/, int step) {
    if (const Workspace* workspace = server.targets().focusWorkspace(bind)) {
      focus(server, windowInCycle(*workspace, step, server.pointerHold()));
    }
    return true;
  }

  bool focusColumnEnd(Server& server, const Keybind& bind, std::string* /*error*/, int step) {
    if (const Workspace* workspace = server.targets().focusWorkspace(bind)) {
      focus(server, step < 0 ? firstColumnWindow(*workspace) : lastColumnWindow(*workspace));
    }
    return true;
  }

  bool focusTabStep(Server& server, const Keybind& bind, std::string* /*error*/, int step) {
    if (Workspace* workspace = server.targets().focusWorkspace(bind)) {
      focus(server, workspace->tabs().stepTarget(step));
    }
    return true;
  }

  bool focusTab(Server& server, const Keybind& bind, std::string* /*error*/) {
    const auto* arg = payloadIf<IndexArg>(bind);
    Workspace* workspace = server.targets().focusWorkspace(bind);
    if (arg != nullptr && workspace != nullptr) {
      focus(server, workspace->tabs().indexTarget(arg->index));
    }
    return true;
  }

  bool focusAcrossLayers(Server& server, const Keybind& bind, std::string* /*error*/) {
    if (const Workspace* workspace = server.targets().focusWorkspace(bind)) {
      using Source = ActionTargets::FocusSource;
      const View* from =
          server.targets().focusedPlacement(bind.wheel != WheelDirection::None ? Source::Layout : Source::Seat);
      focus(server, recentWindowAcrossLayers(*workspace, from, server.registry()));
    }
    return true;
  }

  bool focusLastWindow(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    if (View* view = recentWindowExcept(server.targets().focusedPlacement(), server.registry())) {
      server.navigation().activateWindow(*view);
    }
    return true;
  }

  bool focusWindow(Server& server, const Keybind& bind, std::string* error) {
    return focusById(server, bind, error, Navigation::Pointer::Follows);
  }

  bool focusWindowAndWarp(Server& server, const Keybind& bind, std::string* error) {
    return focusById(server, bind, error, Navigation::Pointer::Warps);
  }

} // namespace umbriel::actions
