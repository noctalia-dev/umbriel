#pragma once

#include "config/config.h"
#include "core/output_identity.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace umbriel {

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
  void clampTitleBarStyle(AppearanceConfig::TitleBar& style);
  AppearanceConfig::TitleBar
  resolveTitleBarStyle(const AppearanceConfig::TitleBar& base, const ResolvedWindowRule& rule);
  ColorsConfig::TitleBar resolveTitleBarColors(const ColorsConfig::TitleBar& base, const ResolvedWindowRule& rule);
  ResolvedLayerRule resolveLayerRules(
      const Config& config, std::optional<std::string_view> layerNamespace, LayerShellLayer layer, uint64_t uptimeMs
  );
  // The globals every [[security_context_rule]] matching the client's metadata
  // grants on top of the base allowed set.
  std::vector<std::string>
  securityContextRuleGlobals(const Config& config, const char* sandboxEngine, const char* appId);
  bool anyWindowRuleHasTitlePattern(const Config& config);

} // namespace umbriel
