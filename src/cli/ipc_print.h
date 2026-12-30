#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string_view>

namespace umbriel {

  using IpcReplyPrinter = void (*)(const nlohmann::json& ok);

  // How the command line shows a command's `ok` value without --json, or null when success prints nothing.
  IpcReplyPrinter ipcReplyPrinter(std::string_view command);

} // namespace umbriel
