#include "config/store.h"

#include "config/fields.h"
#include "config/keybind_parse.h"
#include "core/log.h"
#include "umbriel_data_dir.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace umbriel {

  namespace {

    constexpr Logger kLog("config");

    std::filesystem::path userConfigPath() {
      if (const char* xdgConfigHome = std::getenv("XDG_CONFIG_HOME");
          xdgConfigHome != nullptr && xdgConfigHome[0] != '\0') {
        return std::filesystem::path(xdgConfigHome) / "umbriel/config.toml";
      }
      if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
        return std::filesystem::path(home) / ".config/umbriel/config.toml";
      }
      return std::filesystem::path(".config/umbriel/config.toml");
    }

    enum class ConfigPathKind {
      Missing,
      RegularFile,
      Unavailable,
    };

    struct ConfigPathProbe {
      ConfigPathKind kind = ConfigPathKind::Missing;
      std::error_code error;
    };

    ConfigPathProbe probeConfigPath(const std::filesystem::path& path) {
      std::error_code error;
      const std::filesystem::file_status status = std::filesystem::status(path, error);
      if (error) {
        if (error == std::errc::no_such_file_or_directory || error == std::errc::not_a_directory) {
          return {};
        }
        return {.kind = ConfigPathKind::Unavailable, .error = error};
      }
      if (status.type() == std::filesystem::file_type::not_found) {
        return {};
      }
      return {
          .kind = std::filesystem::is_regular_file(status) ? ConfigPathKind::RegularFile : ConfigPathKind::Unavailable,
          .error = {},
      };
    }

    std::vector<std::filesystem::path> defaultConfigCandidates() {
      std::vector<std::filesystem::path> candidates{userConfigPath()};
      const char* configuredDirs = std::getenv("XDG_CONFIG_DIRS");
      const std::string_view configDirs = configuredDirs != nullptr && configuredDirs[0] != '\0'
          ? std::string_view(configuredDirs)
          : std::string_view("/etc/xdg");
      size_t offset = 0;
      while (offset <= configDirs.size()) {
        const size_t separator = configDirs.find(':', offset);
        const std::string_view directory = configDirs.substr(offset, separator - offset);
        if (!directory.empty()) {
          candidates.push_back(std::filesystem::path(directory) / "umbriel/config.toml");
        }
        if (separator == std::string_view::npos) {
          break;
        }
        offset = separator + 1;
      }

      candidates.push_back(std::filesystem::path(kDataDir) / "umbriel/config.toml");
      return candidates;
    }

    struct ConfigSelection {
      std::filesystem::path root;
      std::vector<std::filesystem::path> watchPaths;
      bool found = false;
    };

    // The first existing candidate wins even if it later fails to parse: lower-priority candidates are never a
    // fallback for a broken file, so the last committed configuration stays active instead.
    ConfigSelection selectDefaultConfig(const std::vector<std::filesystem::path>& candidates) {
      ConfigSelection selection{};
      selection.watchPaths = candidates;
      for (const std::filesystem::path& candidate : candidates) {
        if (probeConfigPath(candidate).kind != ConfigPathKind::Missing) {
          selection.root = candidate;
          selection.found = true;
          return selection;
        }
      }
      selection.root = candidates.empty() ? userConfigPath() : candidates.front();
      if (selection.watchPaths.empty()) {
        selection.watchPaths.push_back(selection.root);
      }
      return selection;
    }

    // Reset the store for a load of `rootPath`, then read it if it is a file. Without one, runtime overrides are still
    // read over the defaults, and the outcome stays Missing so the session keeps reporting that no file was found.
    ConfigParseOutcome parseInto(
        Config& out, toml::table& effective, const std::filesystem::path& rootPath,
        const std::vector<std::filesystem::path>& watchPaths
    ) {
      configStore().beginLoad(watchPaths);
      const ConfigPathProbe root = probeConfigPath(rootPath);
      if (root.kind == ConfigPathKind::Missing) {
        if (configStore().overrides().empty()) {
          return ConfigParseOutcome::Missing;
        }
        return parseConfig(out, effective, nullptr) == ConfigParseOutcome::Loaded ? ConfigParseOutcome::Missing
                                                                                  : ConfigParseOutcome::Failed;
      }
      if (root.kind == ConfigPathKind::Unavailable) {
        const std::string reason = root.error ? root.error.message() : "not a regular file";
        emitDiag(
            ConfigDiagnostic::Severity::Error, nullptr,
            std::format("cannot inspect config file {}: {}", rootPath.string(), reason)
        );
        return ConfigParseOutcome::Failed;
      }
      return parseConfig(out, effective, &rootPath);
    }

    std::string
    errorLines(const std::vector<ConfigDiagnostic>& diagnostics, bool (*selected)(const ConfigDiagnostic&)) {
      std::string lines;
      for (const ConfigDiagnostic& diagnostic : diagnostics) {
        if (!selected(diagnostic)) {
          continue;
        }
        if (!lines.empty()) {
          lines += '\n';
        }
        lines += diagnostic.display();
      }
      return lines;
    }

    bool sameDiagnostic(const ConfigDiagnostic& a, const ConfigDiagnostic& b) {
      return std::tie(a.severity, a.message, a.file, a.line, a.column)
          == std::tie(b.severity, b.message, b.file, b.line, b.column);
    }

  } // namespace

  void ConfigStore::beginLoad(const std::vector<std::filesystem::path>& watchPaths) {
    m_diagnostics.clear();
    m_missingIncludes = false;
    m_watchPaths.clear();
    for (const std::filesystem::path& path : watchPaths) {
      addWatchPath(path);
    }
  }

  void ConfigStore::addDiagnostic(ConfigDiagnostic diagnostic) { m_diagnostics.push_back(std::move(diagnostic)); }

  void ConfigStore::addWatchPath(std::filesystem::path path) {
    if (std::ranges::find(m_watchPaths, path) == m_watchPaths.end()) {
      m_watchPaths.push_back(std::move(path));
    }
  }

  void ConfigStore::sortDiagnostics() {
    // Stable so two diagnostics on the same key keep the order they were found
    // in. File-less entries (whole-config errors) sort first.
    std::ranges::stable_sort(m_diagnostics, [](const ConfigDiagnostic& a, const ConfigDiagnostic& b) {
      return std::tie(a.file, a.line, a.column) < std::tie(b.file, b.line, b.column);
    });
  }

  void ConfigStore::logDiagnostics(const std::vector<ConfigDiagnostic>& diagnostics) const {
    if (!m_logDiagnosticsEnabled) {
      return;
    }
    for (const ConfigDiagnostic& diagnostic : diagnostics) {
      if (diagnostic.severity == ConfigDiagnostic::Severity::Error) {
        kLog.error("{}", diagnostic.display());
      } else {
        kLog.warn("{}", diagnostic.display());
      }
    }
  }

  ConfigReloadResult
  ConfigStore::commit(Config&& config, toml::table&& effective, std::filesystem::path rootPath, bool fileMissing) {
    // Computed before the move, and only after the first load: everything is new
    // the first time through.
    ConfigReloadResult result{
        .success = true,
        .change = m_generation == 0 ? ConfigChange::everything() : ConfigChange::between(m_config, config),
        .effects = m_generation == 0 ? ConfigEffects::everything() : ConfigEffects::between(m_config, config),
    };
    m_config = std::move(config);
    m_effective = std::move(effective);
    m_rootPath = std::move(rootPath);
    m_fileMissing = fileMissing;
    ++m_generation;
    if (result.effects.workspaceLayout) {
      m_workspaceLayoutGeneration = m_generation;
    }
    return result;
  }

  void ConfigStore::setRootPath(std::filesystem::path path, bool explicitPath) {
    m_rootPath = std::move(path);
    m_explicitPath = explicitPath;
  }

  ConfigStore& configStore() {
    static ConfigStore store;
    return store;
  }

  const Config& config() { return configStore().config(); }

  const std::vector<ConfigDiagnostic>& configDiagnostics() { return configStore().diagnostics(); }

  const std::filesystem::path& configRootPath() { return configStore().rootPath(); }

  bool configFileMissing() { return configStore().fileMissing(); }

  bool configHasMissingIncludes() { return configStore().missingIncludes(); }

  void ConfigStore::load(const char* explicitPath) {
    m_overrides.clear();
    ConfigSelection selection;
    if (explicitPath != nullptr) {
      m_implicitCandidates.clear();
      selection.root = std::filesystem::path(explicitPath);
      selection.watchPaths.push_back(selection.root);
    } else {
      m_implicitCandidates = defaultConfigCandidates();
      selection = selectDefaultConfig(m_implicitCandidates);
    }
    setRootPath(selection.root, explicitPath != nullptr);

    Config loaded;
    loaded.keybinds = defaultKeybinds();
    toml::table effective;
    const ConfigParseOutcome outcome = parseInto(loaded, effective, selection.root, selection.watchPaths);
    const bool missing = outcome == ConfigParseOutcome::Missing;
    if (missing) {
      if (m_explicitPath) {
        emitDiag(
            ConfigDiagnostic::Severity::Error, nullptr,
            std::format("config file not found: {}", selection.root.string())
        );
      } else {
        kLog.info("no config file found: {}, using defaults", selection.root.string());
      }
    }
    sortDiagnostics();
    logDiagnostics(m_diagnostics);
    (void)commit(std::move(loaded), std::move(effective), selection.root, missing);
  }

  ConfigReloadResult ConfigStore::replace(const std::filesystem::path& explicitPath, std::string& errors) {
    // save variables modified by parseInto to be restored on error
    const bool missingIncludes = m_missingIncludes;
    auto diagnostics = m_diagnostics;
    auto watchPaths = m_watchPaths;

    ConfigSelection selection;

    selection.root = explicitPath;
    selection.watchPaths.push_back(selection.root);

    Config loaded;
    loaded.keybinds = defaultKeybinds();
    toml::table effective;
    const ConfigParseOutcome outcome = parseInto(loaded, effective, selection.root, selection.watchPaths);

    const bool missing = outcome == ConfigParseOutcome::Missing;

    if (missing) {
      emitDiag(
          ConfigDiagnostic::Severity::Error, nullptr, std::format("config file not found: {}", selection.root.string())
      );
    }
    sortDiagnostics();
    if (outcome != ConfigParseOutcome::Loaded) {
      const auto& diags = configDiagnostics();

      for (const auto& d : diags) {
        if (d.severity == umbriel::ConfigDiagnostic::Severity::Error) {
          errors += d.display();
          errors += '\n';
        }
      }

      m_diagnostics = std::move(diagnostics);
      m_missingIncludes = missingIncludes;
      m_watchPaths = std::move(watchPaths);

      return {};
    }

    m_implicitCandidates.clear();
    setRootPath(selection.root, true);
    logDiagnostics(m_diagnostics);

    return commit(std::move(loaded), std::move(effective), selection.root, missing);
  }

  ConfigReloadResult ConfigStore::reload() {
    const bool missingIncludes = m_missingIncludes;
    ConfigSelection selection;
    if (m_explicitPath) {
      selection.root = m_rootPath;
      selection.watchPaths.push_back(selection.root);
    } else {
      selection = selectDefaultConfig(m_implicitCandidates);
    }

    Config loaded;
    loaded.keybinds = defaultKeybinds();
    toml::table effective;
    const ConfigParseOutcome outcome = parseInto(loaded, effective, selection.root, selection.watchPaths);
    const bool missing = outcome == ConfigParseOutcome::Missing;
    if (m_explicitPath && missing) {
      emitDiag(
          ConfigDiagnostic::Severity::Error, nullptr, std::format("config file not found: {}", selection.root.string())
      );
    }
    sortDiagnostics();
    if (outcome != ConfigParseOutcome::Loaded) {
      if (!m_explicitPath && !selection.found && missing) {
        kLog.info("no config file found: {}, using defaults", selection.root.string());
        logDiagnostics(m_diagnostics);
        return commit(std::move(loaded), std::move(effective), selection.root, true);
      }
      logDiagnostics(m_diagnostics);
      m_missingIncludes = missingIncludes;
      // Watch paths stay those of the failed attempt, so fixing a broken include recovers without touching the root.
      kLog.warn("config reload failed; keeping previous configuration");
      return {};
    }
    logDiagnostics(m_diagnostics);
    return commit(std::move(loaded), std::move(effective), selection.root, false);
  }

  ConfigReloadResult
  ConfigStore::applyOverrides(toml::table overrides, bool rejectNewDiagnostics, std::string& errors) {
    // Restored when the overrides are refused, so the active configuration stays exactly as it was.
    const bool missingIncludes = m_missingIncludes;
    std::vector<ConfigDiagnostic> diagnostics = m_diagnostics;
    std::vector<std::filesystem::path> watchPaths = m_watchPaths;
    toml::table previous = std::exchange(m_overrides, std::move(overrides));

    ConfigSelection selection;
    if (m_explicitPath) {
      selection.root = m_rootPath;
      selection.watchPaths.push_back(selection.root);
    } else {
      selection = selectDefaultConfig(m_implicitCandidates);
    }

    Config loaded;
    loaded.keybinds = defaultKeybinds();
    toml::table effective;
    const ConfigParseOutcome outcome = parseInto(loaded, effective, selection.root, selection.watchPaths);
    const bool missing = outcome == ConfigParseOutcome::Missing;
    if (m_explicitPath && missing) {
      emitDiag(
          ConfigDiagnostic::Severity::Error, nullptr, std::format("config file not found: {}", selection.root.string())
      );
    }
    sortDiagnostics();

    bool refused = outcome == ConfigParseOutcome::Failed || (missing && (m_explicitPath || selection.found));
    if (refused) {
      errors = errorLines(m_diagnostics, [](const ConfigDiagnostic& diagnostic) {
        return diagnostic.severity == ConfigDiagnostic::Severity::Error;
      });
    } else if (rejectNewDiagnostics) {
      // Each active diagnostic excuses one identical new one; whatever is left was introduced by the overrides.
      std::vector<ConfigDiagnostic> active = diagnostics;
      std::vector<ConfigDiagnostic> introduced;
      for (const ConfigDiagnostic& diagnostic : m_diagnostics) {
        const auto match = std::ranges::find_if(active, [&](const ConfigDiagnostic& existing) {
          return sameDiagnostic(existing, diagnostic);
        });
        if (match == active.end()) {
          introduced.push_back(diagnostic);
        } else {
          active.erase(match);
        }
      }
      refused = !introduced.empty();
      errors = errorLines(introduced, [](const ConfigDiagnostic&) { return true; });
    }
    if (refused) {
      if (errors.empty()) {
        errors = "config load failed";
      }
      m_overrides = std::move(previous);
      m_diagnostics = std::move(diagnostics);
      m_missingIncludes = missingIncludes;
      m_watchPaths = std::move(watchPaths);
      return {};
    }
    logDiagnostics(m_diagnostics);
    return commit(std::move(loaded), std::move(effective), selection.root, missing);
  }

  void loadConfig(const char* explicitPath) { configStore().load(explicitPath); }

  void setConfigDiagnosticLogging(bool enabled) { configStore().setDiagnosticLogging(enabled); }

  ConfigReloadResult replaceConfig(const std::filesystem::path& explicitPath, std::string& errors) {
    return configStore().replace(explicitPath, errors);
  }
  ConfigReloadResult reloadConfig() { return configStore().reload(); }

  const std::vector<std::filesystem::path>& configWatchPaths() { return configStore().watchPaths(); }

} // namespace umbriel
