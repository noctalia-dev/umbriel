#pragma once

#include "config/value_parse.h"
#include "server/ipc/reply.h"

#include <optional>
#include <string>

namespace umbriel {

  class OutputTopology;

  // Reads output-create's arguments: the output name and its optional mode, in the config `mode` format
  // ("WIDTHxHEIGHT[@HZ]"). Returns false with `error` set on anything else.
  bool parseOutputCreateArgs(IpcArgs args, std::string& name, std::optional<OutputMode>& mode, std::string& error);

  nlohmann::json outputCreate(OutputTopology& topology, IpcArgs args);
  nlohmann::json outputDestroy(OutputTopology& topology, IpcArgs args);

} // namespace umbriel
