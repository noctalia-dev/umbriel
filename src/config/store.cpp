#include "config/store.h"

#include "config/default_keybinds.h"
#include "config/fields.h"
#include "core/log.h"
#include "umbriel_data_dir.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <unistd.h>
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

    std::vector<std::filesystem::path> defaultConfigCandidates(const char* dataDir) {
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

      if (const char* desktop = std::getenv("UMBRIEL_DESKTOP_ID"); desktop != nullptr && desktop[0] != '\0') {
        if (const char* profile = std::getenv("UMBRIEL_DESKTOP_CONFIG"); profile != nullptr && profile[0] == '/') {
          candidates.emplace_back(profile);
        }
      }
      candidates.push_back(std::filesystem::path(dataDir != nullptr ? dataDir : kDataDir) / "umbriel/config.toml");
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

    // Reads the optional `--overrides` file from disk. A missing file is valid and produces an empty table.
    std::optional<toml::table> readOverridesFile(const std::filesystem::path& path, std::string& error) {
      const ConfigPathProbe probe = probeConfigPath(path);
      if (probe.kind == ConfigPathKind::Missing) {
        return toml::table{};
      }
      if (probe.kind == ConfigPathKind::Unavailable) {
        const std::string reason = probe.error ? probe.error.message() : "not a regular file";
        error = std::format("cannot inspect overrides file {}: {}", path.string(), reason);
        return std::nullopt;
      }
      try {
        return toml::parse_file(path.string());
      } catch (const toml::parse_error& e) {
        const auto& begin = e.source().begin;
        error = std::format("{}:{}:{}: {}", path.string(), begin.line, begin.column, e.description());
        return std::nullopt;
      }
    }

    bool writeOverridesFileAtomic(const std::filesystem::path& path, const toml::table& table, std::string& error) {
      if (table.empty()) {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        if (ec && ec != std::errc::no_such_file_or_directory) {
          error = std::format("cannot remove {}: {}", path.string(), ec.message());
          return false;
        }
        return true;
      }
      const std::filesystem::path dir = path.parent_path();
      if (!dir.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        if (ec) {
          error = std::format("cannot create directory {}: {}", dir.string(), ec.message());
          return false;
        }
      }
      std::ostringstream stream;
      if (!(stream << table << '\n')) {
        error = "failed to serialize overrides table";
        return false;
      }
      const std::string text = stream.str();
      std::string tmpl = (dir / (path.filename().string() + ".tmp.XXXXXX")).string();
      const int fd = mkostemp(tmpl.data(), O_CLOEXEC);
      if (fd < 0) {
        error = std::format("cannot create temporary file for {}: {}", path.string(), std::strerror(errno));
        return false;
      }
      const char* data = text.data();
      size_t remaining = text.size();
      while (remaining > 0) {
        const ssize_t written = write(fd, data, remaining);
        if (written < 0) {
          if (errno == EINTR) {
            continue;
          }
          error = std::format("cannot write {}: {}", path.string(), std::strerror(errno));
          close(fd);
          unlink(tmpl.c_str());
          return false;
        }
        data += written;
        remaining -= static_cast<size_t>(written);
      }
      if (fsync(fd) != 0) {
        error = std::format("cannot flush {}: {}", path.string(), std::strerror(errno));
        close(fd);
        unlink(tmpl.c_str());
        return false;
      }
      if (close(fd) != 0) {
        error = std::format("cannot close {}: {}", path.string(), std::strerror(errno));
        unlink(tmpl.c_str());
        return false;
      }
      if (rename(tmpl.c_str(), path.c_str()) != 0) {
        error = std::format("cannot replace {}: {}", path.string(), std::strerror(errno));
        unlink(tmpl.c_str());
        return false;
      }
      return true;
    }

    std::filesystem::path canonicalPath(const std::filesystem::path& path) {
      std::error_code ec;
      auto resolved = std::filesystem::weakly_canonical(path, ec);
      return ec ? path.lexically_normal() : resolved;
    }

    bool aliasesBaseConfig(
        const std::filesystem::path& overridesPath, const std::filesystem::path& rootPath,
        const std::vector<std::filesystem::path>& baseFiles
    ) {
      const std::filesystem::path target = canonicalPath(overridesPath);
      if (target == canonicalPath(rootPath)) {
        return true;
      }
      return std::ranges::any_of(baseFiles, [&](const std::filesystem::path& file) {
        return target == canonicalPath(file);
      });
    }

    // Reset the store for a load of `rootPath`, then read it if it is a file. Without one, overrides are still
    // read over the defaults, and the outcome stays Missing so the session keeps reporting that no file was found.
    ConfigParseOutcome parseInto(
        Config& out, toml::table& base, Config& baseConfig, toml::table& effective,
        const std::filesystem::path& rootPath, const std::vector<std::filesystem::path>& watchPaths,
        std::vector<std::filesystem::path>* baseFiles = nullptr
    ) {
      configStore().beginLoad(watchPaths);
      if (const auto& overridesPath = configStore().overridesPath()) {
        configStore().addWatchPath(*overridesPath);
      }
      const ConfigPathProbe root = probeConfigPath(rootPath);
      if (root.kind == ConfigPathKind::Missing) {
        if (configStore().overrides().empty() && configStore().persistedOverrides().empty()) {
          return ConfigParseOutcome::Missing;
        }
        return parseConfig(out, base, baseConfig, effective, nullptr, baseFiles) == ConfigParseOutcome::Loaded
            ? ConfigParseOutcome::Missing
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
      return parseConfig(out, base, baseConfig, effective, &rootPath, baseFiles);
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

  ConfigReloadResult ConfigStore::commit(
      Config&& config, toml::table&& base, Config&& baseConfig, toml::table&& effective, std::filesystem::path rootPath,
      bool fileMissing
  ) {
    // Computed before the move, and only after the first load: everything is new
    // the first time through.
    ConfigReloadResult result{
        .success = true,
        .change = m_generation == 0 ? ConfigChange::everything() : ConfigChange::between(m_config, config),
        .effects = m_generation == 0 ? ConfigEffects::everything() : ConfigEffects::between(m_config, config),
    };
    m_config = std::move(config);
    m_base = std::move(base);
    m_baseConfig = std::move(baseConfig);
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

  void ConfigStore::load(const char* explicitPath, const char* overridesPath, const char* dataDir) {
    m_overrides.clear();
    m_persistedOverrides.clear();
    if (overridesPath != nullptr && overridesPath[0] != '\0') {
      m_overridesFilePath = std::filesystem::path(overridesPath);
    } else {
      m_overridesFilePath.reset();
    }
    ConfigSelection selection;
    if (explicitPath != nullptr) {
      m_implicitCandidates.clear();
      selection.root = std::filesystem::path(explicitPath);
      selection.watchPaths.push_back(selection.root);
    } else {
      m_implicitCandidates = defaultConfigCandidates(dataDir);
      selection = selectDefaultConfig(m_implicitCandidates);
    }
    setRootPath(selection.root, explicitPath != nullptr);

    Config loaded;
    loaded.keybinds = defaultKeybinds();
    toml::table base;
    Config baseConfig;
    toml::table effective;
    std::string overridesError;
    bool overridesFailed = false;
    if (m_overridesFilePath) {
      if (auto parsed = readOverridesFile(*m_overridesFilePath, overridesError)) {
        m_persistedOverrides = std::move(*parsed);
      } else {
        overridesFailed = true;
      }
    }
    ConfigParseOutcome outcome = ConfigParseOutcome::Failed;
    if (overridesFailed) {
      beginLoad(selection.watchPaths);
      addWatchPath(*m_overridesFilePath);
      emitDiag(ConfigDiagnostic::Severity::Error, nullptr, std::move(overridesError));
    } else {
      outcome = parseInto(loaded, base, baseConfig, effective, selection.root, selection.watchPaths);
    }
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
    (void)commit(
        std::move(loaded), std::move(base), std::move(baseConfig), std::move(effective), selection.root, missing
    );
  }

  ConfigReloadResult ConfigStore::replace(const std::filesystem::path& explicitPath, std::string& errors) {
    // save variables modified by parseInto to be restored on error
    const bool missingIncludes = m_missingIncludes;
    auto diagnostics = m_diagnostics;
    auto watchPaths = m_watchPaths;
    auto previousPersisted = m_persistedOverrides;

    ConfigSelection selection;

    selection.root = explicitPath;
    selection.watchPaths.push_back(selection.root);

    std::string overridesError;
    if (m_overridesFilePath) {
      auto parsed = readOverridesFile(*m_overridesFilePath, overridesError);
      if (!parsed) {
        errors = overridesError + '\n';
        return {};
      }
      m_persistedOverrides = std::move(*parsed);
    }

    Config loaded;
    loaded.keybinds = defaultKeybinds();
    toml::table base;
    Config baseConfig;
    toml::table effective;
    const ConfigParseOutcome outcome =
        parseInto(loaded, base, baseConfig, effective, selection.root, selection.watchPaths);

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

      m_persistedOverrides = std::move(previousPersisted);
      m_diagnostics = std::move(diagnostics);
      m_missingIncludes = missingIncludes;
      m_watchPaths = std::move(watchPaths);

      return {};
    }

    m_implicitCandidates.clear();
    setRootPath(selection.root, true);
    logDiagnostics(m_diagnostics);

    return commit(
        std::move(loaded), std::move(base), std::move(baseConfig), std::move(effective), selection.root, missing
    );
  }

  ConfigReloadResult ConfigStore::reload() {
    const bool missingIncludes = m_missingIncludes;
    auto previousPersisted = m_persistedOverrides;
    ConfigSelection selection;
    if (m_explicitPath) {
      selection.root = m_rootPath;
      selection.watchPaths.push_back(selection.root);
    } else {
      selection = selectDefaultConfig(m_implicitCandidates);
    }

    std::string overridesError;
    if (m_overridesFilePath) {
      auto parsed = readOverridesFile(*m_overridesFilePath, overridesError);
      if (!parsed) {
        beginLoad(selection.watchPaths);
        addWatchPath(*m_overridesFilePath);
        emitDiag(ConfigDiagnostic::Severity::Error, nullptr, std::move(overridesError));
        logDiagnostics(m_diagnostics);
        m_missingIncludes = missingIncludes;
        kLog.warn("config reload failed; keeping previous configuration");
        return {};
      }
      m_persistedOverrides = std::move(*parsed);
    }

    Config loaded;
    loaded.keybinds = defaultKeybinds();
    toml::table base;
    Config baseConfig;
    toml::table effective;
    const ConfigParseOutcome outcome =
        parseInto(loaded, base, baseConfig, effective, selection.root, selection.watchPaths);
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
        return commit(
            std::move(loaded), std::move(base), std::move(baseConfig), std::move(effective), selection.root, true
        );
      }
      logDiagnostics(m_diagnostics);
      m_persistedOverrides = std::move(previousPersisted);
      m_missingIncludes = missingIncludes;
      // Watch paths stay those of the failed attempt, so fixing a broken include recovers without touching the root.
      kLog.warn("config reload failed; keeping previous configuration");
      return {};
    }
    logDiagnostics(m_diagnostics);
    return commit(
        std::move(loaded), std::move(base), std::move(baseConfig), std::move(effective), selection.root, false
    );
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
    toml::table base;
    Config baseConfig;
    toml::table effective;
    const ConfigParseOutcome outcome =
        parseInto(loaded, base, baseConfig, effective, selection.root, selection.watchPaths);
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
    return commit(
        std::move(loaded), std::move(base), std::move(baseConfig), std::move(effective), selection.root, missing
    );
  }

  ConfigReloadResult
  ConfigStore::commitPersistedOverrides(toml::table overrides, bool rejectNewDiagnostics, std::string& errors) {
    return updatePersistedOverrides(std::move(overrides), rejectNewDiagnostics, errors, WriteMode::Save);
  }

  bool ConfigStore::previewOutputs(const toml::table& overrides, Config& candidate, std::string& errors) {
    return updatePersistedOverrides(overrides, true, errors, WriteMode::Preview, &candidate).success;
  }

  ConfigReloadResult ConfigStore::confirmOutputs(toml::table overrides, std::string& errors) {
    return updatePersistedOverrides(std::move(overrides), true, errors, WriteMode::Confirm);
  }

  ConfigReloadResult ConfigStore::updatePersistedOverrides(
      toml::table overrides, bool rejectNewDiagnostics, std::string& errors, WriteMode mode, Config* candidate
  ) {
    if (!m_overridesFilePath) {
      errors = "no overrides file configured (start umbriel with --overrides <path>)";
      return {};
    }
    const bool missingIncludes = m_missingIncludes;
    std::vector<ConfigDiagnostic> diagnostics = m_diagnostics;
    std::vector<std::filesystem::path> watchPaths = m_watchPaths;
    if (mode != WriteMode::Save) {
      auto disk = readOverridesFile(*m_overridesFilePath, errors);
      if (!disk || *disk != m_persistedOverrides) {
        if (disk) {
          errors = "overrides changed on disk, reload before previewing";
        }
        return {};
      }
    }
    toml::table previous = std::exchange(m_persistedOverrides, std::move(overrides));

    ConfigSelection selection;
    if (m_explicitPath) {
      selection.root = m_rootPath;
      selection.watchPaths.push_back(selection.root);
    } else {
      selection = selectDefaultConfig(m_implicitCandidates);
    }

    const auto checkNewDiagnostics = [&](std::string& outErrors) {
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
      if (!introduced.empty()) {
        outErrors = errorLines(introduced, [](const ConfigDiagnostic&) { return true; });
        return true;
      }
      return false;
    };

    bool refused = false;
    // Validate the durable candidate without ephemeral runtime overrides first so a runtime value cannot mask a bad
    // persisted override that would fail on the next restart.
    if (!m_overrides.empty()) {
      toml::table savedRuntime = std::exchange(m_overrides, {});
      Config durableLoaded;
      durableLoaded.keybinds = defaultKeybinds();
      toml::table durableBase;
      Config durableBaseConfig;
      toml::table durableEffective;
      std::vector<std::filesystem::path> durableBaseFiles;
      const ConfigParseOutcome durableOutcome = parseInto(
          durableLoaded, durableBase, durableBaseConfig, durableEffective, selection.root, selection.watchPaths,
          &durableBaseFiles
      );
      const bool durableMissing = durableOutcome == ConfigParseOutcome::Missing;
      if (m_explicitPath && durableMissing) {
        emitDiag(
            ConfigDiagnostic::Severity::Error, nullptr,
            std::format("config file not found: {}", selection.root.string())
        );
      }
      sortDiagnostics();
      m_overrides = std::move(savedRuntime);
      if (aliasesBaseConfig(*m_overridesFilePath, selection.root, durableBaseFiles)) {
        refused = true;
        errors = "overrides path must not alias the config file or an included file";
      } else if (
          durableOutcome == ConfigParseOutcome::Failed || (durableMissing && (m_explicitPath || selection.found))
      ) {
        refused = true;
        errors = errorLines(m_diagnostics, [](const ConfigDiagnostic& diagnostic) {
          return diagnostic.severity == ConfigDiagnostic::Severity::Error;
        });
      } else if (rejectNewDiagnostics && checkNewDiagnostics(errors)) {
        refused = true;
      }
    }

    Config loaded;
    loaded.keybinds = defaultKeybinds();
    toml::table base;
    Config baseConfig;
    toml::table effective;
    bool missing = false;
    if (!refused) {
      std::vector<std::filesystem::path> baseFiles;
      const ConfigParseOutcome outcome =
          parseInto(loaded, base, baseConfig, effective, selection.root, selection.watchPaths, &baseFiles);
      missing = outcome == ConfigParseOutcome::Missing;
      if (m_explicitPath && missing) {
        emitDiag(
            ConfigDiagnostic::Severity::Error, nullptr,
            std::format("config file not found: {}", selection.root.string())
        );
      }
      sortDiagnostics();

      if (aliasesBaseConfig(*m_overridesFilePath, selection.root, baseFiles)) {
        refused = true;
        errors = "overrides path must not alias the config file or an included file";
      } else if (outcome == ConfigParseOutcome::Failed || (missing && (m_explicitPath || selection.found))) {
        refused = true;
        errors = errorLines(m_diagnostics, [](const ConfigDiagnostic& diagnostic) {
          return diagnostic.severity == ConfigDiagnostic::Severity::Error;
        });
      } else if (rejectNewDiagnostics && checkNewDiagnostics(errors)) {
        refused = true;
      }
    }
    if (!refused && mode != WriteMode::Save && base != m_base) {
      errors = "configuration changed on disk, reload before previewing";
      refused = true;
    }
    if (!refused
        && mode != WriteMode::Preview
        && !writeOverridesFileAtomic(*m_overridesFilePath, m_persistedOverrides, errors)) {
      refused = true;
    }
    if (refused || mode == WriteMode::Preview) {
      if (refused && errors.empty()) {
        errors = "config load failed";
      }
      m_persistedOverrides = std::move(previous);
      m_diagnostics = std::move(diagnostics);
      m_missingIncludes = missingIncludes;
      m_watchPaths = std::move(watchPaths);
      if (!refused) {
        *candidate = std::move(loaded);
        return {.success = true, .change = {}, .effects = {}};
      }
      return {};
    }
    logDiagnostics(m_diagnostics);
    return commit(
        std::move(loaded), std::move(base), std::move(baseConfig), std::move(effective), selection.root, missing
    );
  }

  void loadConfig(const char* explicitPath, const char* overridesPath) {
    configStore().load(explicitPath, overridesPath);
  }

  void setConfigDiagnosticLogging(bool enabled) { configStore().setDiagnosticLogging(enabled); }

  ConfigReloadResult replaceConfig(const std::filesystem::path& explicitPath, std::string& errors) {
    return configStore().replace(explicitPath, errors);
  }
  ConfigReloadResult reloadConfig() { return configStore().reload(); }

  const std::vector<std::filesystem::path>& configWatchPaths() { return configStore().watchPaths(); }

} // namespace umbriel
