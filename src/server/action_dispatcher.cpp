#include "server/action_dispatcher.h"

#include "config/keybind.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <utility>

namespace umbriel {

  ActionDispatcher::ActionDispatcher(const Desktop& desktop, const DesktopOutputs& outputs, Handler handler)
      : m_desktop(desktop), m_outputs(outputs), m_handler(std::move(handler)) {}

  bool ActionDispatcher::run(const Keybind& bind, std::string* error) {
    if (bind.action == KeybindAction::None) {
      return false;
    }
    const bool handled = m_desktop.overview.handleKeybindAction(bind.action) || m_handler(bind, error);
    refreshPendingAloneRules();
    return handled;
  }

  // An action's reply and the inspection after it see alone rules for its final layout, before the arrange that a
  // sleeping output may not run for a while. Running once per action keeps intermediate layouts out of the rules.
  void ActionDispatcher::refreshPendingAloneRules() {
    for (const DesktopOutput* output : m_outputs.all()) {
      WorkspaceGroup* group = m_desktop.workspaces.groupOn(output);
      if (group == nullptr) {
        continue;
      }
      for (size_t index = 0; index < group->workspaceCount(); ++index) {
        if (Workspace* workspace = group->workspaceAt(index); workspace != nullptr && workspace->arrangePending()) {
          workspace->occupancy().refreshRules();
        }
      }
    }
    for (Workspace* workspace : m_desktop.scratchpads.pads().workspaces()) {
      if (workspace->arrangePending()) {
        workspace->occupancy().refreshRules();
      }
    }
  }

} // namespace umbriel
