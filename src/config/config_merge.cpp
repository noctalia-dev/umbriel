#include "config/config_merge.h"

#include "config/config_diag.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <format>
#include <fstream>
#include <memory>
#include <set>
#include <string_view>
#include <system_error>
#include <utility>

namespace umbriel::configmerge {

  namespace {

    void
    report(MergeResult& result, ConfigDiagnostic::Severity severity, const toml::source_region* src, std::string msg) {
      result.diagnostics.push_back(makeDiagnostic(severity, src, std::move(msg)));
    }

    // Like report, but an Error also sets hadError, which fails the load even at startup.
    void
    emit(MergeResult& result, ConfigDiagnostic::Severity severity, const toml::source_region* src, std::string msg) {
      if (severity == ConfigDiagnostic::Severity::Error) {
        result.hadError = true;
      }
      report(result, severity, src, std::move(msg));
    }

    std::filesystem::path canonicalKey(const std::filesystem::path& path) {
      std::error_code error;
      auto key = std::filesystem::weakly_canonical(path, error);
      return error ? path.lexically_normal() : key;
    }

    // toml++ 3.4 corrupts quoted duplicate keys in parse-error descriptions.
    // Reconstruct the key from source until the minimum supported version fixes it.
    std::string keyAtLine(const std::filesystem::path& path, toml::source_index lineNumber) {
      if (lineNumber == 0) {
        return {};
      }

      std::ifstream input(path);
      std::string line;
      for (toml::source_index current = 1; current <= lineNumber; ++current) {
        if (!std::getline(input, line)) {
          return {};
        }
      }

      char quote = '\0';
      bool escaped = false;
      for (size_t i = 0; i < line.size(); ++i) {
        const char character = line[i];
        if (quote != '\0') {
          if (quote == '"' && character == '\\' && !escaped) {
            escaped = true;
            continue;
          }
          if (character == quote && !escaped) {
            quote = '\0';
          }
          escaped = false;
          continue;
        }
        if (character == '"' || character == '\'') {
          quote = character;
          continue;
        }
        if (character != '=') {
          continue;
        }

        size_t begin = 0;
        while (begin < i && std::isspace(static_cast<unsigned char>(line[begin])) != 0) {
          ++begin;
        }
        size_t end = i;
        while (end > begin && std::isspace(static_cast<unsigned char>(line[end - 1])) != 0) {
          --end;
        }
        return line.substr(begin, end - begin);
      }
      return {};
    }

    std::string parseErrorMessage(const toml::parse_error& error, const std::filesystem::path& path) {
      std::string message(error.description());
      constexpr std::string_view duplicatePrefix = "Error while parsing key-value pair: cannot redefine existing ";
      if (!message.starts_with(duplicatePrefix)) {
        return message;
      }

      const std::string key = keyAtLine(path, error.source().begin.line);
      const size_t recordedKey = message.find(" '", duplicatePrefix.size());
      if (key.empty() || recordedKey == std::string::npos) {
        return message;
      }

      // Keep the parser's context and value type, but use the source spelling.
      return message.substr(0, recordedKey + 1) + "'" + key + "'";
    }

    std::string expandEnvironment(std::string_view input) {
      std::string result;
      result.reserve(input.size());
      const auto isNameStart = [](char c) {
        const auto value = static_cast<unsigned char>(c);
        return std::isalpha(value) != 0 || c == '_';
      };
      const auto isNameCharacter = [](char c) {
        const auto value = static_cast<unsigned char>(c);
        return std::isalnum(value) != 0 || c == '_';
      };

      for (std::size_t i = 0; i < input.size();) {
        if (input[i] != '$') {
          result.push_back(input[i++]);
          continue;
        }
        if (i + 1 < input.size() && input[i + 1] == '{') {
          const std::size_t close = input.find('}', i + 2);
          if (close != std::string_view::npos) {
            const std::string name(input.substr(i + 2, close - i - 2));
            if (const char* value = std::getenv(name.c_str()); value != nullptr) {
              result.append(value);
            }
            i = close + 1;
            continue;
          }
        } else if (i + 1 < input.size() && isNameStart(input[i + 1])) {
          std::size_t end = i + 2;
          while (end < input.size() && isNameCharacter(input[end])) {
            ++end;
          }
          const std::string name(input.substr(i + 1, end - i - 1));
          if (const char* value = std::getenv(name.c_str()); value != nullptr) {
            result.append(value);
          }
          i = end;
          continue;
        }
        result.push_back(input[i++]);
      }
      return result;
    }

    std::filesystem::path expandPath(std::string_view raw, const std::filesystem::path& baseDir) {
      std::string expanded = expandEnvironment(raw);
      std::filesystem::path path;
      if (expanded == "~") {
        if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
          path = home;
        } else {
          path = expanded;
        }
      } else if (expanded.starts_with("~/")) {
        if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
          path = std::filesystem::path(home) / expanded.substr(2);
        } else {
          path = expanded;
        }
      } else {
        path = expanded;
      }
      if (!path.is_absolute()) {
        path = baseDir / path;
      }
      return path.lexically_normal();
    }

    struct IncludeDirective {
      struct Entry {
        std::string path;
        toml::source_region source;
      };
      std::vector<Entry> files;
      std::vector<Entry> optionalFiles;
    };

    void readIncludeFiles(
        const toml::node* node, std::string_view name, std::vector<IncludeDirective::Entry>& entries,
        MergeResult& result
    ) {
      if (node == nullptr) {
        return;
      }
      const auto* files = node->as_array();
      if (files == nullptr) {
        emit(
            result, ConfigDiagnostic::Severity::Error, &node->source(),
            std::format("{} must be an array of strings", name)
        );
        return;
      }
      for (const auto& entry : *files) {
        const auto path = entry.value<std::string>();
        if (!path) {
          emit(
              result, ConfigDiagnostic::Severity::Error, &entry.source(),
              std::format("{} entries must be strings", name)
          );
          continue;
        }
        if (path->contains('\0')) {
          emit(
              result, ConfigDiagnostic::Severity::Error, &entry.source(),
              std::format("{} entries cannot contain NUL", name)
          );
          continue;
        }
        entries.push_back({
            .path = *path,
            .source = entry.source(),
        });
      }
    }

    IncludeDirective readInclude(const toml::table& table, MergeResult& result) {
      IncludeDirective directive;
      const toml::node* node = table.get("include");
      if (node == nullptr) {
        return directive;
      }
      const auto* include = node->as_table();
      if (include == nullptr) {
        emit(result, ConfigDiagnostic::Severity::Error, &node->source(), "include must be a table");
        return directive;
      }
      // A malformed directive can hide the only file containing DRM exclusions.
      // Reject it even when the successfully loaded files have no [drm] section.
      for (const auto& [key, value] : *include) {
        if (key.str() != "files" && key.str() != "optional") {
          emit(
              result, ConfigDiagnostic::Severity::Error, &value.source(),
              std::format("unknown key include.{}", key.str())
          );
        }
      }
      readIncludeFiles(include->get("files"), "include.files", directive.files, result);
      const toml::node* optionalNode = include->get("optional");
      if (optionalNode != nullptr) {
        const auto* optional = optionalNode->as_table();
        if (optional == nullptr) {
          emit(result, ConfigDiagnostic::Severity::Error, &optionalNode->source(), "include.optional must be a table");
        } else {
          for (const auto& [key, value] : *optional) {
            if (key.str() != "files") {
              emit(
                  result, ConfigDiagnostic::Severity::Error, &value.source(),
                  std::format("unknown key include.optional.{}", key.str())
              );
            }
          }
          readIncludeFiles(optional->get("files"), "include.optional.files", directive.optionalFiles, result);
        }
      }
      return directive;
    }

    constexpr int kMaxIncludeDepth = 32;

    toml::table loadAndExpand(
        const std::filesystem::path& path, std::set<std::filesystem::path>& visited, MergeResult& result, int depth
    );

    // Preserve declarations before deepMerge loses key source regions and table ordering.
    void recordEffectOrigins(const toml::table& parsed, MergeResult& result) {
      const auto* effects = parsed.get_as<toml::table>("effects");
      if (effects == nullptr) {
        return;
      }
      const auto record = [&](std::string_view type, std::vector<EffectDeclaration>& declarations) {
        const auto* entries = effects->get_as<toml::table>(type);
        if (entries == nullptr) {
          return;
        }
        std::vector<EffectDeclaration> local;
        for (const auto& [key, value] : *entries) {
          (void)value;
          local.push_back({.name = std::string(key.str()), .source = key.source()});
        }
        std::ranges::stable_sort(local, [](const auto& left, const auto& right) {
          return left.source.begin < right.source.begin;
        });
        for (auto& declaration : local) {
          const auto earlier = std::ranges::find(declarations, declaration.name, &EffectDeclaration::name);
          if (earlier != declarations.end()) {
            const auto location = makeDiagnostic(ConfigDiagnostic::Severity::Error, earlier->source, "").location();
            // Like duplicate devices/presets, reject reload but allow startup fallback.
            report(
                result, ConfigDiagnostic::Severity::Error, &declaration.source,
                std::format("effects.{}.{} is also defined in {}", type, declaration.name, location)
            );
          } else {
            declarations.push_back(std::move(declaration));
          }
        }
      };
      record("preset", result.presets);
      record("pool", result.pools);
    }

    toml::table expandFile(
        const std::filesystem::path& path, toml::table parsed, std::set<std::filesystem::path>& visited,
        MergeResult& result, int depth
    ) {
      const auto key = canonicalKey(path);
      if (visited.contains(key)) {
        emit(
            result, ConfigDiagnostic::Severity::Warning, nullptr,
            std::format("include cycle or duplicate skipped: {}", key.string())
        );
        return {};
      }
      visited.insert(key);
      result.loadedFiles.push_back(key);

      IncludeDirective directive = readInclude(parsed, result);
      parsed.erase("include");

      const auto recordOrigins = [&] {
        recordEffectOrigins(parsed, result);
        if (const auto* bindings = parsed.get_as<toml::table>("keybinds")) {
          const auto layer = result.keybindFileCount++;
          for (const auto& [chord, entry] : *bindings) {
            result.keybindLayers.insert_or_assign(std::string(chord.str()), layer);
          }
        }
      };
      if (directive.files.empty() && directive.optionalFiles.empty()) {
        recordOrigins();
        // No includes: return parsed directly, preserving toml++ source regions
        // (copies lose them; only moves keep line/column/path).
        return parsed;
      }

      toml::table base;
      const auto mergeEntries = [&](const std::vector<IncludeDirective::Entry>& entries, bool optional) {
        for (const auto& entry : entries) {
          const auto target = expandPath(entry.path, path.parent_path());
          std::error_code error;
          const std::filesystem::file_status status = std::filesystem::status(target, error);
          if (!error && std::filesystem::is_regular_file(status)) {
            if (depth >= kMaxIncludeDepth) {
              emit(
                  result, ConfigDiagnostic::Severity::Error, &entry.source,
                  std::format("include depth limit ({}) exceeded: {}", kMaxIncludeDepth, target.string())
              );
              continue;
            }
            deepMerge(base, loadAndExpand(target, visited, result, depth + 1));
            continue;
          }
          result.loadedFiles.push_back(canonicalKey(target));
          const bool missing = error == std::errc::no_such_file_or_directory
              || error == std::errc::not_a_directory
              || (!error && status.type() == std::filesystem::file_type::not_found);
          if (missing) {
            if (optional) {
              result.missingOptionalIncludes = true;
              continue;
            }
            result.missingIncludes = true;
            emit(
                result, ConfigDiagnostic::Severity::Warning, &entry.source,
                std::format("include not found: {} (from {})", target.string(), path.string())
            );
            continue;
          }

          const std::string reason = error ? error.message() : "not a regular file";
          emit(
              result, ConfigDiagnostic::Severity::Error, &entry.source,
              std::format("cannot inspect included config file {}: {}", target.string(), reason)
          );
        }
      };
      mergeEntries(directive.files, false);
      mergeEntries(directive.optionalFiles, true);
      recordOrigins();
      deepMerge(base, std::move(parsed));
      return base;
    }

    toml::table loadAndExpand(
        const std::filesystem::path& path, std::set<std::filesystem::path>& visited, MergeResult& result, int depth
    ) {
      toml::table parsed;
      try {
        parsed = toml::parse_file(path.string());
      } catch (const toml::parse_error& error) {
        const auto key = canonicalKey(path);
        if (std::ranges::find(result.loadedFiles, key) == result.loadedFiles.end()) {
          result.loadedFiles.push_back(key);
        }
        auto source = error.source();
        if (source.path == nullptr) {
          source.path = std::make_shared<const std::string>(path.string());
        }
        emit(result, ConfigDiagnostic::Severity::Error, &source, parseErrorMessage(error, path));
        return {};
      }
      return expandFile(path, std::move(parsed), visited, result, depth);
    }

    // Whether every element is a table. That shape is exactly the rule collections (`[[window_rule]]`,
    // `[[layer_rule]]`, `[[security_context_rule]]`, `[[workspace]]`, `[[input.device]]`); nothing else in the
    // vocabulary holds tables in an array, so the merge cannot drift away from the readers.
    bool holdsOnlyTables(const toml::array& array) {
      return std::ranges::all_of(array, [](const toml::node& element) { return element.is_table(); });
    }

  } // namespace

  void deepMerge(toml::table& base, toml::table&& overlay) {
    for (auto&& [key, value] : overlay) {
      if (auto* overlayTable = value.as_table()) {
        if (auto* baseNode = base.get(key)) {
          if (auto* baseTable = baseNode->as_table()) {
            deepMerge(*baseTable, std::move(*overlayTable));
            continue;
          }
        }
      } else if (auto* overlayArray = value.as_array(); overlayArray != nullptr && !overlayArray->empty()) {
        // Rule collections accumulate, so a rule in an include and a rule in the including file both apply, in merge
        // order. Anything else is replaced, including an empty array: that is how a later file drops what earlier
        // files contributed, and it keeps a fixed-arity array such as `output.<name>.position` from outgrowing it.
        if (auto* baseNode = base.get(key)) {
          auto* baseArray = baseNode->as_array();
          if (baseArray != nullptr && holdsOnlyTables(*baseArray) && holdsOnlyTables(*overlayArray)) {
            baseArray->reserve(baseArray->size() + overlayArray->size());
            for (toml::node& element : *overlayArray) {
              baseArray->push_back(std::move(*element.as_table()));
            }
            continue;
          }
        }
      }
      // Move via visit to preserve toml++ source regions (copies reset them).
      value.visit([&](auto&& val) {
        using T = std::decay_t<decltype(val)>;
        base.insert_or_assign(std::string(key.str()), T(std::move(val)));
      });
    }
  }

  MergeResult mergeWithIncludes(const std::filesystem::path& rootFile) {
    MergeResult result;
    std::set<std::filesystem::path> visited;
    result.merged = loadAndExpand(rootFile, visited, result, 0);
    for (const auto& pool : result.pools) {
      const auto preset = std::ranges::find(result.presets, pool.name, &EffectDeclaration::name);
      if (preset == result.presets.end()) {
        continue;
      }
      report(
          result, ConfigDiagnostic::Severity::Warning, &pool.source,
          std::format(
              "ignoring effects.pool.{} (preset with this name declared at {})", pool.name,
              makeDiagnostic(ConfigDiagnostic::Severity::Warning, preset->source, "").location()
          )
      );
      if (auto* effects = result.merged.get_as<toml::table>("effects")) {
        if (auto* pools = effects->get_as<toml::table>("pool")) {
          pools->erase(pool.name);
        }
      }
    }
    return result;
  }

} // namespace umbriel::configmerge
