#include "core/ipc_commands.h"

#include <algorithm>
#include <format>

namespace umbriel {

  const IpcCommandSpec* findIpcCommand(std::string_view name) {
    const auto* spec = std::ranges::find(kIpcCommands, name, &IpcCommandSpec::name);
    return spec != std::end(kIpcCommands) ? spec : nullptr;
  }

  const IpcCommandSpec* findCliCommand(std::string_view word) {
    const IpcCommandSpec* spec = findIpcCommand(word);
    const bool hasWord =
        spec != nullptr && spec->group != IpcCommandGroup::Config && spec->group != IpcCommandGroup::Socket;
    return hasWord ? spec : nullptr;
  }

  const IpcCommandSpec* findConfigCommand(std::string_view verb) {
    const IpcCommandSpec* spec = findIpcCommand(std::format("{}{}", kConfigCommandPrefix, verb));
    return spec != nullptr && spec->group == IpcCommandGroup::Config ? spec : nullptr;
  }

  std::string cliName(const IpcCommandSpec& spec) {
    if (spec.group == IpcCommandGroup::Config) {
      return std::format("config {}", spec.name.substr(kConfigCommandPrefix.size()));
    }
    return std::string(spec.name);
  }

} // namespace umbriel
