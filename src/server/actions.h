#pragma once

#include "config/keybind.h"

#include <string>

namespace umbriel {

  class Server;

  // One action's behaviour. Returns whether the action was consumed, which decides if the key or button that triggered
  // it stays with the compositor; it says nothing about success. A failure is a message in `error` (when non-null),
  // which the IPC `msg` command reports.
  using ActionHandlerFn = bool (*)(Server& server, const Keybind& bind, std::string* error);

  // Null for the sentinels only. The table lives apart from `actionSpecs()`, so the parser stays free of any dependency
  // on Server.
  ActionHandlerFn actionHandlerFor(KeybindAction action);

} // namespace umbriel
