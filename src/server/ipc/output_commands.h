#pragma once

#include "config/value_parse.h"
#include "server/ipc/reply.h"

#include <optional>
#include <string>

namespace umbriel {

  class OutputPreview;
  class OutputTopology;

  // Reads output-create's arguments: the output name and its optional mode, in the config `mode` format
  // ("WIDTHxHEIGHT[@HZ]"). Returns false with `error` set on anything else.
  bool parseOutputCreateArgs(IpcArgs args, std::string& name, std::optional<OutputMode>& mode, std::string& error);

  nlohmann::json outputCreate(OutputTopology& topology, IpcArgs args);
  nlohmann::json outputDestroy(OutputTopology& topology, IpcArgs args);
  // The requests of the display settings: a batch of changes to try out, then the `id` of the preview to keep or drop.
  nlohmann::json outputPreview(OutputPreview& preview, const nlohmann::json& request);
  nlohmann::json outputConfirm(OutputPreview& preview, const nlohmann::json& request);
  nlohmann::json outputRevert(OutputPreview& preview, const nlohmann::json& request);

} // namespace umbriel
