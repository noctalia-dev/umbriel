#include "server/ipc/config_commands.h"

#include "config/config.h"
#include "config/overrides.h"
#include "config/schema.h"
#include "config/store.h"
#include "core/ipc_commands.h"

#include <filesystem>
#include <format>
#include <optional>
#include <utility>

namespace umbriel {

  nlohmann::json configReplace(IpcArgs args, const ConfigLoadedFn& loaded) {
    if (args.size() != 1 || args.front().empty()) {
      return ipcError("usage: config-replace <path>");
    }
    const std::filesystem::path path(args.front());

    if (!path.is_absolute()) {
      return ipcError("path must be an absolute path");
    }

    std::string errors;
    const ConfigReloadResult result = replaceConfig(path, errors);

    if (!result.success) {
      return ipcError(errors.empty() ? "config replace failed" : errors);
    }

    loaded(result);
    return ipcOk();
  }

  nlohmann::json configSet(ConfigStore& store, IpcArgs args, const ConfigLoadedFn& loaded) {
    if (args.size() < 2) {
      return ipcError("usage: config set <key> <value>");
    }
    std::string error;
    const auto key = configoverrides::parseKey(args.front(), error);
    if (!key) {
      return ipcError(error);
    }
    if (key->front() == "include") {
      return ipcError("include cannot be set at runtime");
    }
    // A value the shell split into several words, such as `[1, 2]`, is one value again.
    std::string value;
    for (const std::string& word : args.subspan(1)) {
      if (!value.empty()) {
        value += ' ';
      }
      value += word;
    }
    const auto delta = configoverrides::assignment(*key, value, error);
    if (!delta) {
      return ipcError(error);
    }
    toml::table overrides = store.overrides();
    configoverrides::overlay(overrides, *delta);
    const ConfigReloadResult result = store.applyOverrides(std::move(overrides), true, error);
    if (!result.success) {
      return ipcError(error);
    }
    loaded(result);
    return ipcOk();
  }

  nlohmann::json configGet(const ConfigStore& store, IpcArgs args) {
    if (args.size() != 1) {
      return ipcError("usage: config get <key>");
    }
    std::string error;
    const auto key = configoverrides::parseKey(args.front(), error);
    if (!key) {
      return ipcError(error);
    }
    const nlohmann::json document = configoverrides::activeDocument(store.effective(), store.config());
    const nlohmann::json* value = configoverrides::find(document, *key);
    if (value == nullptr) {
      return ipcError(std::format("unknown config key: {}", args.front()));
    }
    const bool isOverride = configoverrides::contains(store.overrides(), *key)
        || configoverrides::contains(store.persistedOverrides(), *key);
    return ipcOk({{"value", *value}, {"override", isOverride}});
  }

  nlohmann::json configUnset(ConfigStore& store, IpcArgs args, const ConfigLoadedFn& loaded) {
    if (args.size() != 1) {
      return ipcError("usage: config unset <key|--all>");
    }
    std::string error;
    toml::table overrides;
    if (args.front() == kUnsetAllWord) {
      if (store.overrides().empty()) {
        return ipcOk();
      }
    } else {
      const auto key = configoverrides::parseKey(args.front(), error);
      if (!key) {
        return ipcError(error);
      }
      overrides = store.overrides();
      if (!configoverrides::remove(overrides, *key)) {
        return ipcError(std::format("no runtime override at {}", args.front()));
      }
    }
    // Dropping an override can uncover a file value whose warning it hid; that is no reason to keep the override.
    const ConfigReloadResult result = store.applyOverrides(std::move(overrides), false, error);
    if (!result.success) {
      return ipcError(error);
    }
    loaded(result);
    return ipcOk();
  }

  nlohmann::json configDump(const ConfigStore& store) {
    return ipcOk({
        {"base", configoverrides::activeDocument(store.base(), store.baseConfig())},
        {"overrides", configoverrides::toJson(store.persistedOverrides())},
        {"runtime_overrides", configoverrides::toJson(store.overrides())},
        {"effective", configoverrides::activeDocument(store.effective(), store.config())},
        {"overrides_path",
         store.overridesPath() ? nlohmann::json(store.overridesPath()->string()) : nlohmann::json(nullptr)},
    });
  }

  nlohmann::json configSchema() { return ipcOk(configSchemaOptions(registry::describeConfig(Config{}))); }

  nlohmann::json configOverrides(ConfigStore& store, const nlohmann::json& request, const ConfigLoadedFn& loaded) {
    auto next = configoverrides::batch(store.persistedOverrides(), request);
    if (!next) {
      return ipcError(next.error());
    }
    const bool hasSets = request.contains("set") && !request.at("set").empty();
    std::string error;
    const auto result = store.commitPersistedOverrides(std::move(*next), hasSets, error);
    if (!result.success) {
      return ipcError(error);
    }
    loaded(result);
    return ipcOk({
        {"overrides", configoverrides::toJson(store.persistedOverrides())},
        {"effective", configoverrides::activeDocument(store.effective(), store.config())},
    });
  }

} // namespace umbriel
