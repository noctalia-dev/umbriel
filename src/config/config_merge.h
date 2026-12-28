#pragma once

#include "config/config_diag.h"
#include "core/toml.h"

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace umbriel::configmerge {

  struct EffectDeclaration {
    std::string name;
    toml::source_region source;
  };

  struct [[nodiscard]] MergeResult {
    toml::table merged;
    std::map<std::string, size_t, std::less<>> keybindLayers;
    size_t keybindFileCount = 0;
    std::vector<std::filesystem::path> loadedFiles;
    std::vector<ConfigDiagnostic> diagnostics;
    bool hadError = false;
    bool missingIncludes = false;
    bool missingOptionalIncludes = false;
    // Source order within a file, include expansion order across files. Captured before merging tables.
    std::vector<EffectDeclaration> presets;
    std::vector<EffectDeclaration> pools;
  };

  MergeResult mergeWithIncludes(const std::filesystem::path& rootFile);
  void deepMerge(toml::table& base, toml::table&& overlay);

} // namespace umbriel::configmerge
