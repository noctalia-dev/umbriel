#include "server/ipc/output_commands.h"

#include "server/output_topology.h"

namespace umbriel {

  bool parseOutputCreateArgs(IpcArgs args, std::string& name, std::optional<OutputMode>& mode, std::string& error) {
    if (args.empty() || args.size() > 2 || args.front().empty()) {
      error = "usage: output-create <name> [mode]";
      return false;
    }
    name = args.front();
    if (args.size() == 1) {
      return true;
    }
    OutputMode parsed;
    if (!parseOutputMode(args[1], parsed, false)) {
      error = "invalid mode: " + args[1] + " (use WIDTHxHEIGHT[@HZ])";
      return false;
    }
    mode = parsed;
    return true;
  }

  nlohmann::json outputCreate(OutputTopology& topology, IpcArgs args) {
    std::string name;
    std::optional<OutputMode> mode;
    std::string error;
    if (!parseOutputCreateArgs(args, name, mode, error)) {
      return ipcError(error);
    }
    const std::string created = topology.createHeadless(name, mode, &error);
    if (!error.empty()) {
      return ipcError(error);
    }
    return ipcOk(created);
  }

  nlohmann::json outputDestroy(OutputTopology& topology, IpcArgs args) {
    if (args.size() != 1 || args.front().empty()) {
      return ipcError("usage: output-destroy <name>");
    }
    std::string error;
    if (!topology.destroy(args.front(), &error)) {
      return ipcError(error);
    }
    return ipcOk();
  }

} // namespace umbriel
