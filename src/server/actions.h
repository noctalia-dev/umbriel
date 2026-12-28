#pragma once

#include "config/keybind_parse.h"

#include <string>
#include <string_view>

namespace umbriel {

  class Server;
  class View;
  class Workspace;

  // One action's behaviour. Returns whether the action was consumed; a message
  // written to `error` (when non-null) is surfaced by the IPC `msg` command.
  using ActionHandlerFn = bool (*)(Server& server, const Keybind& bind, std::string* error);

  // Null when the action has no implementation, which the caller reports rather than silently ignoring. Keeping the
  // dispatch table separate from `actionSpecs()` lets the parser stay free of any dependency on Server.
  ActionHandlerFn actionHandlerFor(KeybindAction action);

  // True when every advertised action has exactly one handler and every
  // non-sentinel action is advertised.
  bool actionRegistryComplete();

  bool activateWorkspaceById(Server& server, std::string_view id, const std::string& output);

  // Move `view` to `target` (possibly on another output), activate the target workspace, and focus the view. Floats
  // land proportionally via their remembered usable-area fraction. With `follow` clear the window lands on `target`
  // while the seat stays on the source workspace and the cursor stays where it was.
  void moveViewToWorkspace(Server& server, View& view, Workspace& target, bool follow = true);

} // namespace umbriel
