#pragma once

#include "config/change.h"
#include "config/config.h"
#include "core/toml.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace umbriel {

  // One load of the configuration.
  struct ParsedConfig {
    Config config;
    // The files merged without any override, and the same document read on its own.
    toml::table base;
    Config baseConfig;
    // The document `config` was read from.
    toml::table effective;
    // The config file and what it includes.
    std::vector<std::filesystem::path> files;
  };

  // One loaded configuration and everything learned while loading it: `Config`, diagnostics, the set of files to watch
  // (a config that stops `include`-ing a file must stop watching it), and whether a config file exists. A reload
  // replaces all of them at once. `generation()` counts successful reloads; consumers that cache derived state compare
  // it against the generation they cached at.
  class ConfigStore {
  public:
    // Resolve the user, system, or packaged config and load it. Any error,
    // including a missing explicit path, starts with defaults and leaves the
    // diagnostics for the error banner. When `overridesPath` is non-null, that
    // sparse TOML file is layered after the config and its includes. `dataDir`
    // replaces the installed data directory, so a test does not depend on it.
    void load(const char* explicitPath, const char* overridesPath = nullptr, const char* dataDir = nullptr);
    // Replace the root config file. On failure the previous configuration is kept
    // and the generation does not move: a config with a syntax error must not take
    // the session down.
    ConfigReloadResult replace(const std::filesystem::path& explicitPath, std::string& errors);
    // Re-parse. On failure the previous configuration is kept and the generation
    // does not move: a config with a syntax error must not take the session down.
    ConfigReloadResult reload();
    // Re-reads the current config file with `overrides` in place of the active runtime overrides and commits the
    // result. A load that fails, or, when `rejectNewDiagnostics`, reports a diagnostic the active configuration did
    // not, changes nothing and lists why in `errors`, one diagnostic per line.
    ConfigReloadResult applyOverrides(toml::table overrides, bool rejectNewDiagnostics, std::string& errors);
    // Validates `overrides` against the current base config, atomically persists it to `overridesPath()`, and commits
    // the reloaded configuration. Requires `--overrides <path>` to be configured.
    ConfigReloadResult commitPersistedOverrides(toml::table overrides, bool rejectNewDiagnostics, std::string& errors);

    // Resolve an output edit without publishing it, changing the watched files or writing the overrides file.
    bool previewOutputs(const toml::table& overrides, Config& candidate, std::string& errors);
    ConfigReloadResult confirmOutputs(toml::table overrides, std::string& errors);

    const Config& config() const { return m_config; }
    // Values set by `umbriel config set`. Every load lays them over the file, includes, and persisted overrides;
    // `load` starts without.
    const toml::table& overrides() const { return m_overrides; }
    // Values loaded from or written to the `--overrides` file.
    const toml::table& persistedOverrides() const { return m_persistedOverrides; }
    const std::optional<std::filesystem::path>& overridesPath() const { return m_overridesFilePath; }
    // The merged base document (root config and includes) before persisted or runtime overrides.
    const toml::table& base() const { return m_base; }
    // `base()` read on its own, as if no overrides existed.
    const Config& baseConfig() const { return m_baseConfig; }
    // The document the active configuration was read from: file, includes, and overrides merged.
    const toml::table& effective() const { return m_effective; }
    const std::vector<ConfigDiagnostic>& diagnostics() const { return m_diagnostics; }
    // Every path whose change can affect the next reload: implicit lookup
    // candidates, the attempted root, and its includes.
    const std::vector<std::filesystem::path>& watchPaths() const { return m_watchPaths; }
    const std::filesystem::path& rootPath() const { return m_rootPath; }
    // True when the session is running on built-in defaults because no file was
    // found. Drives the "no config" notice on the cheatsheet.
    bool fileMissing() const { return m_fileMissing; }
    uint64_t generation() const { return m_generation; }
    // Generation of the last reload that reapplied workspace layouts.
    uint64_t workspaceLayoutGeneration() const { return m_workspaceLayoutGeneration; }
    bool missingIncludes() const { return m_missingIncludes; }

    // Whether `logDiagnostics` writes to the log at all. The compositor switches this on once it owns a log;
    // `umbriel config validate` leaves it off and prints from `diagnostics()` instead.
    void setDiagnosticLogging(bool enabled) { m_logDiagnosticsEnabled = enabled; }

    // Loader-only writers follow. The read-only API remains above.
    // Keep the active config when a reload fails.
    void beginLoad(const std::vector<std::filesystem::path>& watchPaths);
    // For diagnostics a producer already built, such as a merge result.
    void addDiagnostic(ConfigDiagnostic diagnostic);
    // The sink the section readers append to directly.
    std::vector<ConfigDiagnostic>& mutableDiagnostics() { return m_diagnostics; }
    // Ignores duplicates: the same file can be included from several places.
    void addWatchPath(std::filesystem::path path);
    // Put diagnostics back into source order. Readers emit in whatever order they run, and unknown-key reports come
    // last (after a section has finished), so without this the list jumps around the file.
    void sortDiagnostics();
    // Adopt a successfully parsed config and the documents it was read from, and bump the generation.
    ConfigReloadResult commit(ParsedConfig&& parsed, std::filesystem::path rootPath, bool fileMissing);
    void setMissingIncludes(bool missing) { m_missingIncludes = missing; }
    void setRootPath(std::filesystem::path path, bool explicitPath);

  private:
    enum class WriteMode : uint8_t { Save, Preview, Confirm };
    ConfigReloadResult updatePersistedOverrides(
        toml::table overrides, bool rejectNewDiagnostics, std::string& errors, WriteMode mode,
        Config* candidate = nullptr
    );
    Config m_config;
    toml::table m_overrides;
    toml::table m_persistedOverrides;
    std::optional<std::filesystem::path> m_overridesFilePath;
    toml::table m_base;
    Config m_baseConfig;
    toml::table m_effective;
    std::vector<ConfigDiagnostic> m_diagnostics;
    std::vector<std::filesystem::path> m_watchPaths;
    // Captured before configured environment variables are applied. Reloads
    // recheck this fixed search order instead of letting the config redirect
    // its own source through HOME or the XDG variables.
    std::vector<std::filesystem::path> m_implicitCandidates;
    std::filesystem::path m_rootPath;
    bool m_explicitPath = false;
    bool m_fileMissing = false;
    bool m_missingIncludes = false;
    uint64_t m_generation = 0;
    uint64_t m_workspaceLayoutGeneration = 0;
    bool m_logDiagnosticsEnabled = false;

    // Write one load's diagnostics to the log. Called where the load's outcome is decided, never while parsing: the
    // set about to be committed, or on a failed reload the rejected attempt's, which is what explains the refusal.
    void logDiagnostics(const std::vector<ConfigDiagnostic>& diagnostics) const;
  };

  // The process-wide store, read by consumers below Server on render paths. The layout and parsing layers take their
  // settings as arguments and do not reach for this.
  ConfigStore& configStore();

} // namespace umbriel
