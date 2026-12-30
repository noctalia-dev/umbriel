#include "config/resolve_workspaces.h"

#include "config/resolve_layout.h"
#include "config/resolve_outputs.h"

#include <algorithm>
#include <string>
#include <utility>
#include <variant>

namespace umbriel {

  namespace {

    const OutputRule::WorkspaceInventory*
    workspaceInventoryForIdentity(const Config& config, const OutputIdentity& identity) {
      const OutputRule* rule = findOutputRule(config, identity);
      return rule != nullptr && rule->workspaces ? &*rule->workspaces : nullptr;
    }

    const OutputRule::WorkspaceInventory*
    workspaceInventoryForOutput(const Config& config, std::string_view outputName) {
      const auto rule = std::ranges::find_if(config.outputs, [&](const OutputRule& candidate) {
        return outputNamesEqual(candidate.name, outputName);
      });
      if (rule != config.outputs.end() && rule->workspaces) {
        return &*rule->workspaces;
      }
      return nullptr;
    }

    size_t workspaceInventorySize(const OutputRule::WorkspaceInventory& inventory) {
      if (const auto* count = std::get_if<size_t>(&inventory)) {
        return *count;
      }
      if (const auto* names = std::get_if<std::vector<std::string>>(&inventory)) {
        return names->size();
      }
      return 0;
    }

    bool workspaceRuleMatches(const WorkspaceConfig& rule, const OutputRule::WorkspaceInventory& inventory) {
      if (rule.index) {
        if (std::holds_alternative<OutputRule::GlobalWorkspaces>(inventory)) {
          return *rule.index >= 1 && static_cast<size_t>(*rule.index) <= kMaxWorkspaces;
        }
        return static_cast<size_t>(*rule.index) <= workspaceInventorySize(inventory);
      }
      return !rule.name.empty();
    }

    bool dynamicRuleMatches(const WorkspaceConfig& rule) {
      if (rule.index) {
        return *rule.index >= 1 && static_cast<size_t>(*rule.index) <= kMaxWorkspaces;
      }
      return !rule.name.empty();
    }

  } // namespace

  const OutputRule* uniqueFixedWorkspaceOwner(const Config& config, size_t index) {
    const OutputRule* owner = nullptr;
    for (const OutputRule& output : config.outputs) {
      if (!output.workspaces || index >= workspaceInventorySize(*output.workspaces)) {
        continue;
      }
      if (owner != nullptr) {
        return nullptr;
      }
      owner = &output;
    }
    return owner;
  }

  const OutputRule* uniqueFixedWorkspaceOwner(const Config& config, std::string_view name) {
    const OutputRule* owner = nullptr;
    for (const OutputRule& output : config.outputs) {
      const auto* names = output.workspaces ? std::get_if<std::vector<std::string>>(&*output.workspaces) : nullptr;
      if (names == nullptr || std::ranges::find(*names, name) == names->end()) {
        continue;
      }
      if (owner != nullptr) {
        return nullptr;
      }
      owner = &output;
    }
    return owner;
  }

  bool resolveWorkspaceCaptureBlocked(
      const Config& config, std::optional<std::string_view> name, size_t index, const OutputIdentity* output
  ) {
    return std::ranges::any_of(config.workspaceRules, [&](const WorkspaceConfig& rule) {
      if (!rule.blockCapture.value_or(false)) {
        return false;
      }
      if (!rule.index) {
        return name && rule.name == *name;
      }
      return static_cast<size_t>(*rule.index - 1) == index
          && (rule.output.empty()
              || (output != nullptr && outputNameMatch(*output, rule.output) != OutputNameMatch::None));
    });
  }

  bool workspaceRuleTargetExists(const Config& config, const WorkspaceConfig& rule) {
    if (!rule.output.empty()) {
      const auto* inventory = workspaceInventoryForOutput(config, rule.output);
      return inventory != nullptr ? workspaceRuleMatches(rule, *inventory) : dynamicRuleMatches(rule);
    }

    if (dynamicRuleMatches(rule)) {
      return true;
    }
    return std::ranges::any_of(config.outputs, [&](const auto& output) {
      const auto* inventory = workspaceInventoryForOutput(config, output.name);
      return inventory != nullptr && workspaceRuleMatches(rule, *inventory);
    });
  }

  std::vector<DeclaredWorkspace> resolveDeclaredWorkspaces(const Config& config) {
    std::vector<DeclaredWorkspace> declared;
    int nextOrder = 1;
    for (const OutputRule& output : config.outputs) {
      if (!output.workspaces) {
        continue;
      }
      const auto* names = std::get_if<std::vector<std::string>>(&*output.workspaces);
      if (names == nullptr) {
        continue;
      }
      for (const std::string& name : *names) {
        if (std::ranges::any_of(declared, [&](const DeclaredWorkspace& existing) { return existing.name == name; })) {
          continue;
        }
        declared.push_back({
            .name = name,
            .homeOutput = output.name,
            .persistent = true,
            .order = nextOrder++,
        });
      }
    }
    for (const WorkspaceConfig& rule : config.workspaceRules) {
      if (rule.name.empty() || rule.index) {
        continue;
      }
      const auto existing = std::ranges::find(declared, rule.name, &DeclaredWorkspace::name);
      if (existing != declared.end()) {
        if (!rule.homeOutput.empty()) {
          existing->homeOutput = rule.homeOutput;
        }
        if (rule.persistent) {
          existing->persistent = *rule.persistent;
        }
        if (rule.order) {
          existing->order = *rule.order;
        }
        continue;
      }
      declared.push_back({
          .name = rule.name,
          .homeOutput = rule.homeOutput,
          .persistent = rule.persistent.value_or(true),
          .order = rule.order.value_or(nextOrder++),
      });
    }
    std::ranges::stable_sort(declared, {}, &DeclaredWorkspace::order);
    return declared;
  }

  std::optional<DeclaredWorkspace> findDeclaredWorkspace(const Config& config, std::string_view name) {
    const auto declared = resolveDeclaredWorkspaces(config);
    const auto match = std::ranges::find(declared, name, &DeclaredWorkspace::name);
    if (match == declared.end()) {
      return std::nullopt;
    }
    return *match;
  }

  size_t resolveDynamicWorkspaceMinimum(const Config& config, const OutputIdentity& identity) {
    const OutputRule* rule = findOutputRule(config, identity);
    return rule != nullptr ? static_cast<size_t>(std::max(1, rule->minWorkspaces)) : 1;
  }

  ResolvedWorkspaceSet resolveWorkspacesForOutput(const Config& config, const OutputIdentity& identity) {
    const auto* inventory = workspaceInventoryForIdentity(config, identity);
    ResolvedWorkspaceSet result;
    if (inventory == nullptr) {
      result.dynamic = true;
      const size_t sentinels = config.workspaces.emptyAbove ? 2 : 1;
      const size_t count = std::max(resolveDynamicWorkspaceMinimum(config, identity), sentinels);
      result.workspaces.reserve(count);
      for (size_t index = 0; index < count; ++index) {
        result.workspaces.push_back(
            {std::to_string(index + 1), false, resolveUnnamedWorkspaceLayout(config, identity, index)}
        );
      }
      return result;
    }

    if (const auto* count = std::get_if<size_t>(inventory)) {
      result.workspaces.reserve(*count);
      for (size_t index = 0; index < *count; ++index) {
        result.workspaces.push_back(
            {std::to_string(index + 1), false, resolveUnnamedWorkspaceLayout(config, identity, index)}
        );
      }
      return result;
    }

    // Both "global" and string-list shorthand use global strip mode; declared
    // named workspaces are materialized globally by the server.
    result.global = true;
    return result;
  }

} // namespace umbriel
