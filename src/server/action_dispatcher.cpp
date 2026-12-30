#include "server/action_dispatcher.h"

#include "config/keybind.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "server/actions.h"
#include "server/server.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"

namespace umbriel {

  bool ActionDispatcher::run(const Keybind& bind, std::string* error) {
    if (bind.action == KeybindAction::None) {
      return false;
    }
    const ActionHandlerFn handler = actionHandlerFor(bind.action);
    if (handler == nullptr) {
      if (error != nullptr) {
        *error = "action has no handler";
      }
      return false;
    }
    Overview* overview = m_server.overview();
    const bool handled =
        (overview != nullptr && overview->handleKeybindAction(bind.action)) || handler(m_server, bind, error);
    refreshPendingAloneRules();
    return handled;
  }

  // An action's reply and the inspection after it see alone rules for its final layout, before the arrange that a
  // sleeping output may not run for a while. Running once per action keeps intermediate layouts out of the rules.
  void ActionDispatcher::refreshPendingAloneRules() {
    for (const DesktopOutput* output : m_server.desktopOutputs().all()) {
      WorkspaceGroup* group = m_server.workspaceInventory().groupOn(output);
      if (group == nullptr) {
        continue;
      }
      for (size_t index = 0; index < group->workspaceCount(); ++index) {
        if (Workspace* workspace = group->workspaceAt(index); workspace != nullptr && workspace->arrangePending()) {
          workspace->occupancy().refreshRules();
        }
      }
    }
    if (m_server.scratchpadManager() != nullptr) {
      for (Workspace* workspace : m_server.scratchpadManager()->pads().workspaces()) {
        if (workspace->arrangePending()) {
          workspace->occupancy().refreshRules();
        }
      }
    }
  }

} // namespace umbriel
