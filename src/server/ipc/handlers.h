#pragma once

#include "core/ipc_commands.h"
#include "server/ipc/reply.h"

namespace umbriel {

  class Server;

  struct IpcRequest {
    // The words of a command that takes them.
    IpcArgs args;
    // The whole request, for a command with typed fields.
    const nlohmann::json& fields;
  };

  // Runs a command that finishes before its reply (see ipcRunsToCompletion) and returns the reply.
  nlohmann::json handleIpcCommand(Server& server, IpcCommand command, const IpcRequest& request);

  // The current state an event family carries, the same one its command replies with.
  nlohmann::json ipcEventSnapshot(Server& server, IpcEvent event);

} // namespace umbriel
