#pragma once

#include "config/config.h"
#include "core/output_identity.h"

#include <cstdint>
#include <optional>
#include <string_view>

namespace umbriel {

  // Validation uses the same inventory rules as runtime resolution.
  bool workspaceRuleTargetExists(const Config& config, const WorkspaceConfig& rule);
  // Privacy is additive: any matching workspace rule can require protection.
  bool resolveWorkspaceCaptureBlocked(
      const Config& config, std::optional<std::string_view> name, size_t index, const OutputIdentity* output = nullptr
  );

  // Client identity a compositor may never have received. An unset value matches no pattern; a set but empty one
  // matches a pattern that accepts the empty string, such as `^$`.
  inline std::optional<std::string_view> ruleText(const char* value) {
    return value != nullptr ? std::optional<std::string_view>(value) : std::nullopt;
  }

  inline constexpr uint64_t kStartupRuleDurationMs = 60'000;

  // What the `match` selectors test about one window. An unset string matches no pattern; see ruleText.
  struct WindowRuleFacts {
    // NOLINTBEGIN(readability-redundant-member-init): callers name only the facts they know.
    std::optional<std::string_view> appId{};
    std::optional<std::string_view> title{};
    std::optional<std::string_view> xdgTag{};
    ContentType contentType = ContentType::None;
    WindowRuleState state{};
    // The output the window is on or about to open on; null matches no `match.output` selector.
    const OutputIdentity* output = nullptr;
    // The title it mapped with, or the current one before that.
    std::optional<std::string_view> initialTitle{};
    // The sandbox engine of the client's security context, unset for a client outside one.
    std::optional<std::string_view> sandboxEngine{};
    // NOLINTEND(readability-redundant-member-init)
  };
  ResolvedWindowRule resolveWindowRules(const Config& config, const WindowRuleFacts& facts, uint64_t uptimeMs);
  inline constexpr double kMinTitleBarGlyphStroke = 0.5;
  void clampTitleBarStyle(Config::Appearance::TitleBar& style);
  Config::Appearance::TitleBar
  resolveTitleBarStyle(const Config::Appearance::TitleBar& base, const ResolvedWindowRule& rule);
  Config::Colors::TitleBar resolveTitleBarColors(const Config::Colors::TitleBar& base, const ResolvedWindowRule& rule);
  ResolvedLayerRule resolveLayerRules(
      const Config& config, std::optional<std::string_view> layerNamespace, LayerShellLayer layer, uint64_t uptimeMs
  );
  // The globals every [[security_context_rule]] matching the client's metadata
  // grants on top of the base allowed set.
  std::vector<std::string>
  securityContextRuleGlobals(const Config& config, const char* sandboxEngine, const char* appId);
  bool anyWindowRuleHasTitlePattern(const Config& config);
  // Return the sole fixed-output inventory containing this zero-based workspace
  // position. Null means no fixed owner or an ambiguous owner.
  const OutputRule* uniqueFixedWorkspaceOwner(const Config& config, size_t index);
  // Return the sole fixed-output inventory containing this exact workspace
  // name. Null means no fixed owner or an ambiguous owner.
  const OutputRule* uniqueFixedWorkspaceOwner(const Config& config, std::string_view name);
  // Descriptor-specific output sections override connector fallbacks.
  const OutputRule* findOutputRule(const Config& config, const OutputIdentity& identity);
  // Direction the output arranges its workspaces along; vertical when no rule matches.
  WorkspaceAxis resolveWorkspaceAxis(const Config& config, const OutputIdentity& identity);
  ResolvedLayoutConfig resolveGlobalLayout(const Config& config);
  // A scratchpad's layout: [layout] with `stacking` as the mode, then the pad's own `layout` keys. A name without a
  // definition, as the implicit pad has, gets only the first part.
  ResolvedLayoutConfig resolveScratchpadLayout(const Config& config, std::string_view name);
  ResolvedLayoutConfig
  resolveWorkspaceLayout(const Config& config, const OutputIdentity& identity, std::string_view name, size_t index);
  // Resolve layout for an unattached named workspace (no current output).
  ResolvedLayoutConfig resolveDetachedWorkspaceLayout(const Config& config, std::string_view name);
  // Resolve an unnamed dynamic workspace. Its numeric protocol label is not an
  // explicit name selector, so only index rules match it.
  ResolvedLayoutConfig
  resolveUnnamedWorkspaceLayout(const Config& config, const OutputIdentity& identity, size_t index);
  // Merged, globally unique named workspace declarations in canonical order.
  std::vector<DeclaredWorkspace> resolveDeclaredWorkspaces(const Config& config);
  std::optional<DeclaredWorkspace> findDeclaredWorkspace(const Config& config, std::string_view name);
  ResolvedWorkspaceSet resolveWorkspacesForOutput(const Config& config, const OutputIdentity& identity);
  // Workspace count a dynamic output never shrinks below.
  size_t resolveDynamicWorkspaceMinimum(const Config& config, const OutputIdentity& identity);

} // namespace umbriel
