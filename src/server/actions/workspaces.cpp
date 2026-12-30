#include "config/config.h"
#include "focus/focus_manager.h"
#include "scene/desktop_output.h"
#include "server/actions/handlers.h"
#include "server/actions/navigation.h"
#include "server/actions/targets.h"
#include "server/server.h"
#include "view/view.h"
#include "workspace/scratchpad.h"
#include "workspace/window_transfer.h"
#include "workspace/workspace.h"
#include "workspace/workspace_commands.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <variant>

namespace umbriel::actions {

  namespace {
    using FocusSource = ActionTargets::FocusSource;

    void sendWindow(Server& server, View& view, Workspace& target, bool follow) {
      if (moveWindowToWorkspace(view, target, follow, *server.scratchpadManager(), server.focus()) && follow) {
        server.navigation().followWindow(view);
      }
    }

    void sendColumn(Server& server, Workspace& source, Workspace& target) {
      if (View* followed =
              moveColumnToWorkspace(source, target, std::nullopt, *server.scratchpadManager(), server.focus())) {
        server.navigation().followWindow(*followed);
      }
    }
  } // namespace

  bool switchWorkspace(Server& server, const Keybind& bind, std::string* error) {
    const auto* selector = payloadIf<WorkspaceArg>(bind);
    if (selector == nullptr) {
      return reject(error, "action carries no workspace selector");
    }
    DesktopOutput* here = server.desktopOutputs().preferred();
    const auto* name = std::get_if<WorkspaceName>(&selector->reference);
    const bool pull = name != nullptr
        && (selector->pull || config().workspaces.crossOutputSwitch == CrossOutputSwitch::Pull)
        && server.workspaceInventory().groupOn(here) != nullptr;
    if (!pull) {
      const auto target = server.targets().workspaceToShow(*selector);
      if (!target) {
        return reject(error, target.error());
      }
      server.navigation().selectWorkspace(**target);
      return true;
    }
    // Pulling moves the workspace here and never sends this output's workspace away: both outputs keep their own
    // inventories, and the source shows its previous workspace.
    const auto pulled = pullWorkspace(name->value, selector->create, *here, server.workspaceInventory());
    if (!pulled) {
      return reject(error, pulled.error());
    }
    if (pulled->moved) {
      server.navigation().workspaceArrived(*here);
    } else {
      server.navigation().selectWorkspace(*pulled->workspace);
    }
    return true;
  }

  bool switchWorkspaceStep(Server& server, const Keybind& /*bind*/, std::string* /*error*/, int step) {
    const Workspace* active = server.workspaceInventory().active();
    WorkspaceGroup* group = active != nullptr ? active->group() : nullptr;
    if (Workspace* target = group != nullptr ? nextWorkspaceToShow(*group, step) : nullptr) {
      group->select(target);
    }
    return true;
  }

  bool switchToLastWorkspace(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    const Workspace* current = server.workspaceInventory().active();
    Workspace* target = current != nullptr ? previouslyShownWorkspace(*current, server.workspaceInventory()) : nullptr;
    if (target == nullptr) {
      return true;
    }
    WorkspaceGroup* group = target->group();
    const bool here = group->output() == nullptr || group->output() == server.desktopOutputs().preferred();
    server.navigation().selectWorkspace(*target);
    if (here && group->active() != nullptr) {
      server.navigation().pointerToWindow(group->active()->focusedView());
    }
    return true;
  }

  bool sendWindowToWorkspace(Server& server, const Keybind& bind, std::string* error, bool follow) {
    const auto* selector = payloadIf<WorkspaceArg>(bind);
    if (selector == nullptr) {
      return reject(error, "action carries no workspace selector");
    }
    View* view = server.targets().focusedPlacement(FocusSource::Scratchpad);
    if (view == nullptr && server.focus().scratchpadHoldsFocus()) {
      return true;
    }
    if (view == nullptr) {
      view = server.targets().focusedPlacement(FocusSource::Recent);
    }
    if (view == nullptr && !follow) {
      // Nothing to move: no-op without materializing an empty workspace.
      return true;
    }
    const auto target = server.targets().workspaceToShow(*selector);
    if (!target) {
      return reject(error, target.error());
    }
    if (view != nullptr) {
      sendWindow(server, *view, **target, follow);
    } else {
      server.navigation().selectWorkspace(**target);
    }
    return true;
  }

  bool
  sendWindowToWorkspaceStep(Server& server, const Keybind& /*bind*/, std::string* /*error*/, int step, bool follow) {
    const Workspace* source = server.targets().workspace();
    Workspace* target = source != nullptr ? steppedWorkspace(*source, step) : nullptr;
    View* view = server.targets().focusedPlacement(FocusSource::Scratchpad);
    if (view == nullptr) {
      view = server.targets().focusedPlacement(FocusSource::Layout);
    }
    if (target != nullptr && view != nullptr) {
      sendWindow(server, *view, *target, follow);
    }
    return true;
  }

  bool sendColumnToWorkspace(Server& server, const Keybind& bind, std::string* error) {
    const auto* selector = payloadIf<WorkspaceArg>(bind);
    if (selector == nullptr) {
      return reject(error, "action carries no workspace selector");
    }
    Workspace* source = server.targets().workspace();
    if (source == nullptr) {
      return true;
    }
    const auto target = server.targets().workspaceToShow(*selector);
    if (!target) {
      return reject(error, target.error());
    }
    sendColumn(server, *source, **target);
    return true;
  }

  bool sendColumnToWorkspaceStep(Server& server, const Keybind& /*bind*/, std::string* /*error*/, int step) {
    Workspace* source = server.targets().workspace();
    if (Workspace* target = source != nullptr ? steppedWorkspace(*source, step) : nullptr) {
      sendColumn(server, *source, *target);
    }
    return true;
  }

  bool reorderWorkspace(Server& server, const Keybind& /*bind*/, std::string* /*error*/, int step) {
    const Workspace* workspace = server.workspaceInventory().active();
    if (workspace != nullptr && workspace->group() != nullptr) {
      workspace->group()->moveActiveWorkspace(step);
    }
    return true;
  }

  // Swaps the active workspace's windows with any selected workspace, on this or another output, then follows them:
  // the selected workspace becomes active and keeps the arrangement the windows had. Workspace names and indices stay
  // where they are, so this is how a fixed-name layout "renumbers" a workspace.
  bool swapWorkspace(Server& server, const Keybind& bind, std::string* error) {
    const auto* selector = payloadIf<WorkspaceArg>(bind);
    if (selector == nullptr) {
      return reject(error, "action carries no workspace selector");
    }
    const auto target = server.targets().shownWorkspace(*selector);
    if (!target) {
      return reject(error, target.error());
    }
    Workspace* source = server.workspaceInventory().active();
    if (source == nullptr) {
      return reject(error, "no active workspace");
    }
    if (*target == source) {
      return true;
    }
    if (View* followed = swapWindows(*source, **target, config().input.cursor.followsFocus, server.focus())) {
      server.navigation().followWindow(*followed);
    }
    server.navigation().followWindowsTo(**target);
    return true;
  }

  bool returnWorkspaceHome(Server& server, const Keybind& bind, std::string* error) {
    const auto* arg = payloadIf<WorkspaceReturnHomeArg>(bind);
    if (arg == nullptr) {
      return reject(error, "action carries no workspace return target");
    }
    std::string message;
    if (arg->all) {
      server.workspaceInventory().returnAllHome(&message);
      return message.empty() || reject(error, std::move(message));
    }
    const auto workspace = arg->workspace
        ? server.targets().anyWorkspace(*arg->workspace)
        : std::expected<Workspace*, std::string>(server.workspaceInventory().active());
    if (!workspace) {
      return reject(error, workspace.error());
    }
    if (*workspace == nullptr) {
      return reject(error, "no active workspace");
    }
    return server.workspaceInventory().returnHome(**workspace, &message) || reject(error, std::move(message));
  }

  bool toggleShowDesktop(Server& server, const Keybind& /*bind*/, std::string* /*error*/) {
    if (Workspace* workspace = server.workspaceInventory().active()) {
      workspace->toggleShowDesktop();
    }
    return true;
  }

} // namespace umbriel::actions
