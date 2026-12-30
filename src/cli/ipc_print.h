#pragma once

#include "core/ipc_commands.h"

#include <nlohmann/json_fwd.hpp>

namespace umbriel {

  using IpcReplyPrinter = void (*)(const nlohmann::json& ok);

  // How the command line shows a command's `ok` value without --json, or null when success prints nothing.
  IpcReplyPrinter ipcReplyPrinter(IpcCommand command);

} // namespace umbriel
