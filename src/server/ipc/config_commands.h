#pragma once

#include "server/ipc/reply.h"

#include <functional>

namespace umbriel {

  class ConfigStore;
  struct ConfigReloadResult;

  // Brings the session in line with a configuration that just became active.
  using ConfigLoadedFn = std::function<void(const ConfigReloadResult&)>;

  // Reading and overriding the running configuration.

  nlohmann::json configReplace(IpcArgs args, const ConfigLoadedFn& loaded);
  nlohmann::json configSet(ConfigStore& store, IpcArgs args, const ConfigLoadedFn& loaded);
  nlohmann::json configGet(const ConfigStore& store, IpcArgs args);
  nlohmann::json configUnset(ConfigStore& store, IpcArgs args, const ConfigLoadedFn& loaded);
  nlohmann::json configDump(const ConfigStore& store);
  nlohmann::json configSchema();
  // Applies a batch of set and unset mutations to the `--overrides` file.
  nlohmann::json configOverrides(ConfigStore& store, const nlohmann::json& request, const ConfigLoadedFn& loaded);

} // namespace umbriel
