#include "config/resolve_rules.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <regex>
#include <tuple>
#include <utility>
#include <variant>

namespace umbriel {

  namespace {

    // A rule without a pattern places no constraint, which an empty pattern does not change. With any, the value must
    // be present and one of them must match: a client that never set an identity string matches nothing, while one that
    // set it to empty matches a pattern accepting the empty string.
    constexpr size_t kMaxRuleMatchLength = 1024;

    bool patternMatches(const RegexPatterns& patterns, const std::optional<std::string_view>& value) {
      if (!patterns.constrains()) {
        return true;
      }
      if (!value.has_value()) {
        return false;
      }
      // Client-controlled titles and IDs can be arbitrarily long; cap before backtracking regex matching.
      const std::string_view bounded = value->substr(0, kMaxRuleMatchLength);
      return std::ranges::any_of(patterns.regexes, [&](const std::regex& regex) {
        return std::regex_search(bounded.begin(), bounded.end(), regex);
      });
    }

    // `match.output` searches the connector name and the EDID descriptor, so a rule can name a port
    // ("HDMI-A-1") or a panel ("AU Optronics 0x6693 Unknown"). Like output rules, a display reporting no
    // EDID fields at all only answers to its connector: its descriptor would be "Unknown Unknown Unknown".
    bool outputPatternMatches(const RegexPatterns& patterns, const OutputIdentity* output) {
      if (!patterns.constrains()) {
        return true;
      }
      if (output == nullptr) {
        return false;
      }
      const auto matches = [&](std::string_view value) {
        return !value.empty() && std::ranges::any_of(patterns.regexes, [&](const std::regex& regex) {
          return std::regex_search(value.begin(), value.end(), regex);
        });
      };
      if (matches(output->connector)) {
        return true;
      }
      if (output->make.empty() && output->model.empty() && output->serial.empty()) {
        return false;
      }
      return matches(outputDescriptor(*output));
    }

    // Unlike window rules, the whole value must match: a substring grant would let an application choose an ID
    // embedding someone else's pattern.
    bool matchesWhole(const RegexPatterns& patterns, std::string_view value) {
      if (value.empty() || value.size() > kMaxRuleMatchLength) {
        return false;
      }
      return std::ranges::any_of(patterns.regexes, [&](const std::regex& regex) {
        return std::regex_match(value.begin(), value.end(), regex);
      });
    }

    // Whether `selector`, when set, is `value`.
    template <typename T> bool agrees(const std::optional<T>& selector, const T& value) {
      return !selector || *selector == value;
    }

    bool workspaceMatches(const std::optional<WorkspaceReference>& selector, const WindowRuleState& state) {
      if (!selector) {
        return true;
      }
      if (const auto* name = std::get_if<WorkspaceName>(&*selector)) {
        return state.workspaceName == name->value;
      }
      return state.workspaceIndex == std::get<WorkspaceIndex>(*selector).value;
    }

    bool ruleMatches(const WindowRuleMatch& match, const WindowRuleFacts& facts, bool atStartup) {
      const WindowRuleState& state = facts.state;
      return agrees(match.matchContentType, facts.contentType)
          && agrees(match.matchFocused, state.focused)
          && agrees(match.matchFloating, state.floating)
          && agrees(match.matchFullscreen, state.fullscreen)
          && agrees(match.matchMaximized, state.maximized)
          && agrees(match.matchMaximizedToEdges, state.maximizedToEdges)
          && agrees(match.matchPinned, state.pinned)
          && agrees(match.matchScratchpad, state.scratchpad)
          && agrees(match.matchAlone, state.alone)
          && agrees(match.matchOnlyWindow, state.onlyWindow)
          && agrees(match.matchDialog, state.dialog)
          && agrees(match.matchCastTarget, state.castTarget)
          && agrees(match.matchAtStartup, atStartup)
          && workspaceMatches(match.matchWorkspace, state)
          && (match.matchLayouts.empty() || (state.layout && std::ranges::contains(match.matchLayouts, *state.layout)))
          && patternMatches(match.appIdPatterns, facts.appId)
          && patternMatches(match.titlePatterns, facts.title)
          && patternMatches(match.initialTitlePatterns, facts.initialTitle)
          && patternMatches(match.xdgTagPatterns, facts.xdgTag)
          && patternMatches(match.sandboxEnginePatterns, facts.sandboxEngine)
          && outputPatternMatches(match.outputPatterns, facts.output);
    }

    // The settings a matching rule overwrites one by one, last writer wins.
    constexpr std::tuple kWindowSettings{
        &ResolvedWindowRule::defaultOutput,
        &ResolvedWindowRule::defaultFloating,
        &ResolvedWindowRule::defaultPosition,
        &ResolvedWindowRule::defaultWorkspace,
        &ResolvedWindowRule::defaultScratchpad,
        &ResolvedWindowRule::defaultScrollingColumn,
        &ResolvedWindowRule::defaultScrollingColumnOrder,
        &ResolvedWindowRule::defaultColumnDisplay,
        &ResolvedWindowRule::defaultFullscreen,
        &ResolvedWindowRule::defaultMaximizeToEdges,
        &ResolvedWindowRule::defaultMaximize,
        &ResolvedWindowRule::defaultFocused,
        &ResolvedWindowRule::inheritScratchpad,
        &ResolvedWindowRule::defaultPinned,
        &ResolvedWindowRule::focusOnActivate,
        &ResolvedWindowRule::windowedFullscreen,
        &ResolvedWindowRule::attachToParent,
        &ResolvedWindowRule::confinePointer,
        &ResolvedWindowRule::touchpadScrollFactor,
        &ResolvedWindowRule::allowShortcutsInhibit,
        &ResolvedWindowRule::backgroundRender,
        &ResolvedWindowRule::blockCapture,
        &ResolvedWindowRule::blockMove,
        &ResolvedWindowRule::vrr,
        &ResolvedWindowRule::allowTearing,
        &ResolvedWindowRule::hdr,
        &ResolvedWindowRule::dimBehind,
        &ResolvedWindowRule::opacity,
        &ResolvedWindowRule::blur,
        &ResolvedWindowRule::blurPopups,
        &ResolvedWindowRule::blurClientRequests,
        &ResolvedWindowRule::blurIgnoreAlpha,
        &ResolvedWindowRule::blurOptimized,
        &ResolvedWindowRule::titleBar,
        &ResolvedWindowRule::titleBarButtons,
        &ResolvedWindowRule::titleBarHeight,
        &ResolvedWindowRule::titleBarFont,
        &ResolvedWindowRule::titleBarTitleAlign,
        &ResolvedWindowRule::titleBarButtonPosition,
        &ResolvedWindowRule::titleBarButtonCornerRadius,
        &ResolvedWindowRule::titleBarButtonSize,
        &ResolvedWindowRule::titleBarButtonGap,
        &ResolvedWindowRule::titleBarButtonPadding,
        &ResolvedWindowRule::titleBarButtonGlyph,
        &ResolvedWindowRule::titleBarButtonGlyphSize,
        &ResolvedWindowRule::titleBarButtonGlyphStroke,
        &ResolvedWindowRule::titleBarButtonBackground,
        &ResolvedWindowRule::borderColorFocused,
        &ResolvedWindowRule::borderColorUnfocused,
        &ResolvedWindowRule::borderColorOuter,
        &ResolvedWindowRule::titleBarBackground,
        &ResolvedWindowRule::titleBarBackgroundUnfocused,
        &ResolvedWindowRule::titleBarText,
        &ResolvedWindowRule::titleBarTextUnfocused,
        &ResolvedWindowRule::titleBarClose,
        &ResolvedWindowRule::titleBarCloseGlyph,
        &ResolvedWindowRule::titleBarCloseGlyphHover,
        &ResolvedWindowRule::titleBarMaximize,
        &ResolvedWindowRule::titleBarMaximizeGlyph,
        &ResolvedWindowRule::titleBarMaximizeGlyphHover,
        &ResolvedWindowRule::titleBarMinimize,
        &ResolvedWindowRule::titleBarMinimizeGlyph,
        &ResolvedWindowRule::titleBarMinimizeGlyphHover,
        &ResolvedWindowRule::borderWidth,
        &ResolvedWindowRule::outerBorderWidth,
        &ResolvedWindowRule::cornerRadius,
        &ResolvedWindowRule::shadow,
        &ResolvedWindowRule::borderEffect,
        &ResolvedWindowRule::borderUnfocused,
        &ResolvedWindowRule::windowEffect,
        &ResolvedWindowRule::backdropEffect,
        &ResolvedWindowRule::animationWindowsInEnabled,
        &ResolvedWindowRule::animationWindowsInDurationMs,
        &ResolvedWindowRule::animationWindowsInCurve,
        &ResolvedWindowRule::animationWindowsInStyle,
        &ResolvedWindowRule::animationWindowsInScale,
        &ResolvedWindowRule::animationWindowsOutEnabled,
        &ResolvedWindowRule::animationWindowsOutDurationMs,
        &ResolvedWindowRule::animationWindowsOutCurve,
        &ResolvedWindowRule::animationWindowsOutStyle,
        &ResolvedWindowRule::animationWindowsOutScale,
        &ResolvedWindowRule::animationWindowsMoveEnabled,
        &ResolvedWindowRule::animationWindowsMoveDurationMs,
        &ResolvedWindowRule::animationWindowsMoveCurve,
        &ResolvedWindowRule::animationWindowsResizeEnabled,
        &ResolvedWindowRule::animationWindowsResizeDurationMs,
        &ResolvedWindowRule::animationWindowsResizeCurve,
        &ResolvedWindowRule::animationWindowsOpacityEnabled,
        &ResolvedWindowRule::animationWindowsOpacityDurationMs,
        &ResolvedWindowRule::animationWindowsOpacityCurve,
        &ResolvedWindowRule::animationBorderEnabled,
        &ResolvedWindowRule::animationBorderDurationMs,
        &ResolvedWindowRule::animationBorderCurve,
        &ResolvedWindowRule::animationDimUnfocusedEnabled,
        &ResolvedWindowRule::animationDimUnfocusedDurationMs,
        &ResolvedWindowRule::animationDimUnfocusedCurve,
        &ResolvedWindowRule::animationDimUnfocusedDim,
        &ResolvedWindowRule::animationWindowsInEffect,
        &ResolvedWindowRule::animationWindowsOutEffect,
        &ResolvedWindowRule::animationWindowsMoveEffect,
        &ResolvedWindowRule::animationBorderEffect,
        &ResolvedWindowRule::animationDimUnfocusedEffect,
    };

    // An extent given in pixels replaces an earlier fraction and the other way round.
    struct ExtentSetting {
      std::optional<int> ResolvedWindowRule::* pixels;
      std::optional<double> ResolvedWindowRule::* fraction;
    };
    constexpr std::array kWindowExtents{
        ExtentSetting{&ResolvedWindowRule::defaultFloatingWidthPx, &ResolvedWindowRule::defaultFloatingWidth},
        ExtentSetting{&ResolvedWindowRule::defaultFloatingHeightPx, &ResolvedWindowRule::defaultFloatingHeight},
        ExtentSetting{&ResolvedWindowRule::defaultScrollingExtentPx, &ResolvedWindowRule::defaultScrollingExtent},
    };

    constexpr std::tuple kLayerSettings{
        &ResolvedLayerRule::backdropEffect, &ResolvedLayerRule::cornerRadius, &ResolvedLayerRule::blur,
        &ResolvedLayerRule::blurPopups,     &ResolvedLayerRule::dimBehind,    &ResolvedLayerRule::ignoreAlpha,
        &ResolvedLayerRule::optimized,      &ResolvedLayerRule::blockCapture,
    };

    struct AnySetting {
      template <typename T> operator std::optional<T>() const;
    };
    template <typename Settings, size_t Count>
    constexpr bool kHoldsSettings = []<size_t... Index>(std::index_sequence<Index...>) {
      return requires { Settings{(static_cast<void>(Index), AnySetting{})...}; };
    }(std::make_index_sequence<Count>{});
    // A setting missing from the lists above would be read and then ignored.
    template <typename Settings, size_t Count>
    constexpr bool kListsEverySetting = kHoldsSettings<Settings, Count> && !kHoldsSettings<Settings, Count + 1>;
    static_assert(
        kListsEverySetting<ResolvedWindowRule, std::tuple_size_v<decltype(kWindowSettings)> + 2 * kWindowExtents.size()>
    );
    static_assert(kListsEverySetting<ResolvedLayerRule, std::tuple_size_v<decltype(kLayerSettings)>>);

    template <typename Settings, typename... Member>
    void overwriteSettings(Settings& target, const Settings& rule, const std::tuple<Member...>& members) {
      const auto overwrite = [&](auto member) {
        if (rule.*member) {
          target.*member = rule.*member;
        }
      };
      std::apply([&](auto... member) { (overwrite(member), ...); }, members);
    }

  } // namespace

  ResolvedWindowRule resolveWindowRules(const Config& config, const WindowRuleFacts& facts, uint64_t uptimeMs) {
    ResolvedWindowRule resolved;
    for (const WindowRule& rule : config.windowRules) {
      if (!ruleMatches(rule, facts, uptimeMs < kStartupRuleDurationMs)) {
        continue;
      }
      overwriteSettings<ResolvedWindowRule>(resolved, rule, kWindowSettings);
      for (const auto& [pixels, fraction] : kWindowExtents) {
        if (rule.*pixels || rule.*fraction) {
          resolved.*pixels = rule.*pixels;
          resolved.*fraction = rule.*fraction;
        }
      }
    }
    return resolved;
  }

  void clampTitleBarStyle(AppearanceConfig::TitleBar& style) {
    if (style.buttonSize == 0 || style.buttonSize > style.height) {
      style.buttonSize = std::clamp(style.buttonSize, 1, style.height);
    }
    if (style.buttonGlyphSize == 0) {
      style.buttonGlyphSize = 1;
    }
    if (style.buttonGlyphStroke != -1.0 && style.buttonGlyphStroke < kMinTitleBarGlyphStroke) {
      style.buttonGlyphStroke = kMinTitleBarGlyphStroke;
    }
  }

  AppearanceConfig::TitleBar
  resolveTitleBarStyle(const AppearanceConfig::TitleBar& base, const ResolvedWindowRule& rule) {
    AppearanceConfig::TitleBar style = base;
    const auto overwrite = [](auto& target, const auto& value) {
      if (value) {
        target = *value;
      }
    };
    overwrite(style.mode, rule.titleBar);
    overwrite(style.height, rule.titleBarHeight);
    overwrite(style.font, rule.titleBarFont);
    overwrite(style.titleAlign, rule.titleBarTitleAlign);
    overwrite(style.buttonPosition, rule.titleBarButtonPosition);
    overwrite(style.buttonCornerRadius, rule.titleBarButtonCornerRadius);
    overwrite(style.buttonSize, rule.titleBarButtonSize);
    overwrite(style.buttonGap, rule.titleBarButtonGap);
    overwrite(style.buttonPadding, rule.titleBarButtonPadding);
    overwrite(style.buttonGlyph, rule.titleBarButtonGlyph);
    overwrite(style.buttonGlyphSize, rule.titleBarButtonGlyphSize);
    overwrite(style.buttonGlyphStroke, rule.titleBarButtonGlyphStroke);
    overwrite(style.buttonBackground, rule.titleBarButtonBackground);
    overwrite(style.buttons, rule.titleBarButtons);
    clampTitleBarStyle(style);
    return style;
  }

  ColorsConfig::TitleBar resolveTitleBarColors(const ColorsConfig::TitleBar& base, const ResolvedWindowRule& rule) {
    return {
        .background = rule.titleBarBackground.value_or(base.background),
        .backgroundUnfocused = rule.titleBarBackgroundUnfocused.value_or(base.backgroundUnfocused),
        .text = rule.titleBarText.value_or(base.text),
        .textUnfocused = rule.titleBarTextUnfocused.value_or(base.textUnfocused),
        .close = rule.titleBarClose.value_or(base.close),
        .closeGlyph = rule.titleBarCloseGlyph.value_or(base.closeGlyph),
        .closeGlyphHover = rule.titleBarCloseGlyphHover.value_or(base.closeGlyphHover),
        .maximize = rule.titleBarMaximize.value_or(base.maximize),
        .maximizeGlyph = rule.titleBarMaximizeGlyph.value_or(base.maximizeGlyph),
        .maximizeGlyphHover = rule.titleBarMaximizeGlyphHover.value_or(base.maximizeGlyphHover),
        .minimize = rule.titleBarMinimize.value_or(base.minimize),
        .minimizeGlyph = rule.titleBarMinimizeGlyph.value_or(base.minimizeGlyph),
        .minimizeGlyphHover = rule.titleBarMinimizeGlyphHover.value_or(base.minimizeGlyphHover),
    };
  }

  ResolvedLayerRule resolveLayerRules(
      const Config& config, std::optional<std::string_view> layerNamespace, LayerShellLayer layer, uint64_t uptimeMs
  ) {
    ResolvedLayerRule resolved;
    for (const LayerRule& rule : config.layerRules) {
      if (agrees(rule.matchLayer, layer)
          && agrees(rule.matchAtStartup, uptimeMs < kStartupRuleDurationMs)
          && patternMatches(rule.namespacePatterns, layerNamespace)) {
        overwriteSettings<ResolvedLayerRule>(resolved, rule, kLayerSettings);
      }
    }
    return resolved;
  }

  std::vector<std::string>
  securityContextRuleGlobals(const Config& config, const char* sandboxEngine, const char* appId) {
    const std::string_view engineView = sandboxEngine != nullptr ? sandboxEngine : "";
    const std::string_view appIdView = appId != nullptr ? appId : "";
    std::vector<std::string> globals;
    for (const auto& rule : config.securityContextRules) {
      if (rule.sandboxEnginePatterns.constrains() && !matchesWhole(rule.sandboxEnginePatterns, engineView)) {
        continue;
      }
      if (rule.appIdPatterns.constrains() && !matchesWhole(rule.appIdPatterns, appIdView)) {
        continue;
      }
      for (const std::string& global : rule.allowGlobals) {
        if (std::ranges::find(globals, global) == globals.end()) {
          globals.push_back(global);
        }
      }
    }
    return globals;
  }

  bool anyWindowRuleHasTitlePattern(const Config& config) {
    return std::ranges::any_of(config.windowRules, [](const WindowRule& rule) {
      return rule.titlePatterns.constrains();
    });
  }

} // namespace umbriel
