#include "server/ipc/output_commands.h"

#include "output/output_topology.h"

namespace umbriel {

  namespace {
    // 0, which no preview has, for a request without a valid one.
    uint64_t previewId(const nlohmann::json& request) {
      const auto field = request.find("id");
      return field != request.end() && field->is_number_unsigned() ? field->get<uint64_t>() : 0;
    }

    nlohmann::json previewReply(const OutputPreview::Result& result) {
      return result ? ipcOk() : ipcError(result.error());
    }
  } // namespace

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

  nlohmann::json outputPreview(OutputPreview& preview, const nlohmann::json& request) {
    const auto started = preview.start(request);
    return started ? ipcOk({{"id", started->id}, {"timeout_ms", started->timeoutMs}}) : ipcError(started.error());
  }

  nlohmann::json outputConfirm(OutputPreview& preview, const nlohmann::json& request) {
    return previewReply(preview.confirm(previewId(request)));
  }

  nlohmann::json outputRevert(OutputPreview& preview, const nlohmann::json& request) {
    return previewReply(preview.revert(previewId(request)));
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
