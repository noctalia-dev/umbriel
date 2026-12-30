#include "config/resolve.h"

#include <algorithm>
#include <optional>
#include <regex>
#include <string>
#include <vector>

namespace umbriel {

  namespace {
    int tabBarGap(const Config& config, int layoutGap) {
      const Config::Appearance::TabBar& bar = config.appearance.tabBar;
      if (bar.attach != TabBarAttach::None) {
        return 0;
      }
      return bar.gap < 0 ? layoutGap : bar.gap;
    }

    UnderfullStripAlign resolveUnderfullStrip(
        std::optional<UnderfullStripAlign> alignment, std::optional<bool> center, UnderfullStripAlign inherited
    ) {
      if (alignment) {
        return *alignment;
      }
      if (center) {
        return *center ? UnderfullStripAlign::Center : UnderfullStripAlign::Start;
      }
      return inherited;
    }

    const OutputRule* matchingOutputRule(const Config& config, const OutputIdentity& identity) {
      const OutputRule* connectorRule = nullptr;
      for (const OutputRule& rule : config.outputs) {
        switch (outputNameMatch(identity, rule.name)) {
        case OutputNameMatch::Descriptor:
          return &rule;
        case OutputNameMatch::Connector:
          connectorRule = &rule;
          break;
        case OutputNameMatch::None:
          break;
        }
      }
      return connectorRule;
    }

    const OutputRule::WorkspaceInventory*
    workspaceInventoryForIdentity(const Config& config, const OutputIdentity& identity) {
      const OutputRule* rule = matchingOutputRule(config, identity);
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

    void applyWorkspaceLayoutOverrides(
        const Config& config, ResolvedLayoutConfig& resolved, const WorkspaceLayoutOverrides& overrides
    ) {
      if (overrides.mode) {
        resolved.mode = *overrides.mode;
      }
      if (overrides.gap) {
        resolved.gap = *overrides.gap;
      }
      if (overrides.struts.left) {
        resolved.struts.left = *overrides.struts.left;
      }
      if (overrides.struts.right) {
        resolved.struts.right = *overrides.struts.right;
      }
      if (overrides.struts.top) {
        resolved.struts.top = *overrides.struts.top;
      }
      if (overrides.struts.bottom) {
        resolved.struts.bottom = *overrides.struts.bottom;
      }
      if (overrides.scrolling.defaultExtentFraction) {
        resolved.scrolling.defaultExtentFraction = overrides.scrolling.defaultExtentFraction;
      }
      resolved.scrolling.underfullStrip = resolveUnderfullStrip(
          overrides.scrolling.underfullStripAlign, overrides.scrolling.centerUnderfullStrip,
          resolved.scrolling.underfullStrip
      );
      if (overrides.scrolling.centerFocused) {
        resolved.scrolling.centerFocused = *overrides.scrolling.centerFocused;
      }
      if (overrides.scrolling.centerOnOverviewSelect) {
        resolved.scrolling.centerOnOverviewSelect = *overrides.scrolling.centerOnOverviewSelect;
      }
      if (overrides.dwindle.preserveSplit) {
        resolved.dwindle.preserveSplit = *overrides.dwindle.preserveSplit;
      }
      if (overrides.dwindle.newTowardCursor) {
        resolved.dwindle.newTowardCursor = *overrides.dwindle.newTowardCursor;
      }
      if (overrides.master.defaultWidthFraction) {
        resolved.master.defaultWidthFraction = *overrides.master.defaultWidthFraction;
      }
      if (overrides.master.newOnTop) {
        resolved.master.newOnTop = *overrides.master.newOnTop;
      }
      if (overrides.master.newBecomesMaster) {
        resolved.master.newBecomesMaster = *overrides.master.newBecomesMaster;
      }
      if (overrides.master.position) {
        resolved.master.position = *overrides.master.position;
      }
      if (overrides.stacking.dropZones) {
        resolved.stacking.dropZones = *overrides.stacking.dropZones;
      }
      for (const auto member : kDropZoneActionMembers) {
        if (const std::optional<DropZoneAction>& action = overrides.stacking.dropZoneActions.*member) {
          resolved.stacking.dropZoneActions.*member = action;
        }
      }
      if (overrides.extentPresets) {
        resolved.extentPresets = *overrides.extentPresets;
      }
      if (overrides.newExitsFullscreen) {
        resolved.newExitsFullscreen = *overrides.newExitsFullscreen;
      }
      if (overrides.clientMaximize) {
        resolved.clientMaximize = *overrides.clientMaximize;
      }
      if (overrides.newFloatingPlacement) {
        resolved.newFloatingPlacement = *overrides.newFloatingPlacement;
      }
      if (overrides.tabs.defaultDisplay) {
        resolved.tabs.defaultDisplay = *overrides.tabs.defaultDisplay;
      }
      if (overrides.tabs.newTabPosition) {
        resolved.tabs.newTabPosition = *overrides.tabs.newTabPosition;
      }
      if (overrides.tabs.wrapFocus) {
        resolved.tabs.wrapFocus = *overrides.tabs.wrapFocus;
      }
      if (overrides.tabs.scrollSwitchesTabs) {
        resolved.tabs.scrollSwitchesTabs = *overrides.tabs.scrollSwitchesTabs;
      }
      if (overrides.tabs.middleClickCloses) {
        resolved.tabs.middleClickCloses = *overrides.tabs.middleClickCloses;
      }
      resolved.tabs.barGap = tabBarGap(config, resolved.gap);
      const int borderWidth = config.appearance.totalBorderWidth();
      resolved.totalGap = resolved.gap + 2 * borderWidth;
      resolved.edgePad = resolved.gap + borderWidth;
    }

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

  const OutputRule* findOutputRule(const Config& config, const OutputIdentity& identity) {
    return matchingOutputRule(config, identity);
  }

  WorkspaceAxis resolveWorkspaceAxis(const Config& config, const OutputIdentity& identity) {
    const OutputRule* rule = matchingOutputRule(config, identity);
    return rule != nullptr ? rule->workspaceAxis : WorkspaceAxis::Vertical;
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

  ResolvedWindowRule resolveWindowRules(
      const Config& config, std::optional<std::string_view> appId, std::optional<std::string_view> title,
      std::optional<std::string_view> xdgTag, ContentType contentType, const WindowRuleState& state, uint64_t uptimeMs,
      const OutputIdentity* output, std::optional<std::string_view> initialTitle,
      std::optional<std::string_view> sandboxEngine
  ) {
    ResolvedWindowRule resolved;

    for (const auto& rule : config.windowRules) {
      if (!patternMatches(rule.appIdPatterns, appId)
          || !patternMatches(rule.titlePatterns, title)
          || !patternMatches(rule.initialTitlePatterns, initialTitle)
          || !patternMatches(rule.xdgTagPatterns, xdgTag)
          || !patternMatches(rule.sandboxEnginePatterns, sandboxEngine)
          || !outputPatternMatches(rule.outputPatterns, output)) {
        continue;
      }
      if (rule.matchContentType && *rule.matchContentType != contentType) {
        continue;
      }
      if (rule.matchWorkspace) {
        if (const auto* name = std::get_if<WorkspaceName>(&*rule.matchWorkspace)) {
          if (!state.workspaceName || *state.workspaceName != name->value) {
            continue;
          }
        } else if (const auto* index = std::get_if<WorkspaceIndex>(&*rule.matchWorkspace)) {
          if (!state.workspaceIndex || *state.workspaceIndex != index->value) {
            continue;
          }
        }
      }
      if (!rule.matchLayouts.empty()
          && (!state.layout || std::ranges::find(rule.matchLayouts, *state.layout) == rule.matchLayouts.end())) {
        continue;
      }
      if (rule.matchFocused && *rule.matchFocused != state.focused) {
        continue;
      }
      if (rule.matchFloating && *rule.matchFloating != state.floating) {
        continue;
      }
      if (rule.matchFullscreen && *rule.matchFullscreen != state.fullscreen) {
        continue;
      }
      if (rule.matchMaximized && *rule.matchMaximized != state.maximized) {
        continue;
      }
      if (rule.matchMaximizedToEdges && *rule.matchMaximizedToEdges != state.maximizedToEdges) {
        continue;
      }
      if (rule.matchPinned && *rule.matchPinned != state.pinned) {
        continue;
      }
      if (rule.matchScratchpad && *rule.matchScratchpad != state.scratchpad) {
        continue;
      }
      if (rule.matchAlone && *rule.matchAlone != state.alone) {
        continue;
      }
      if (rule.matchOnlyWindow && *rule.matchOnlyWindow != state.onlyWindow) {
        continue;
      }
      if (rule.matchDialog && *rule.matchDialog != state.dialog) {
        continue;
      }
      if (rule.matchCastTarget && *rule.matchCastTarget != state.castTarget) {
        continue;
      }
      if (rule.matchAtStartup && *rule.matchAtStartup != (uptimeMs < kStartupRuleDurationMs)) {
        continue;
      }
      // Last writer wins: overwrite each field the rule sets.
      if (rule.defaultOutput) {
        resolved.defaultOutput = rule.defaultOutput;
      }
      if (rule.defaultFloating) {
        resolved.defaultFloating = rule.defaultFloating;
      }
      if (rule.defaultFloatingWidthPx || rule.defaultFloatingWidth) {
        resolved.defaultFloatingWidthPx = rule.defaultFloatingWidthPx;
        resolved.defaultFloatingWidth = rule.defaultFloatingWidth;
      }
      if (rule.defaultFloatingHeightPx || rule.defaultFloatingHeight) {
        resolved.defaultFloatingHeightPx = rule.defaultFloatingHeightPx;
        resolved.defaultFloatingHeight = rule.defaultFloatingHeight;
      }
      if (rule.defaultPosition) {
        resolved.defaultPosition = rule.defaultPosition;
      }
      if (rule.defaultScrollingExtentPx || rule.defaultScrollingExtent) {
        resolved.defaultScrollingExtentPx = rule.defaultScrollingExtentPx;
        resolved.defaultScrollingExtent = rule.defaultScrollingExtent;
      }
      if (rule.defaultWorkspace) {
        resolved.defaultWorkspace = rule.defaultWorkspace;
      }
      if (rule.defaultScratchpad) {
        resolved.defaultScratchpad = rule.defaultScratchpad;
      }
      if (rule.defaultScrollingColumn) {
        resolved.defaultScrollingColumn = rule.defaultScrollingColumn;
      }
      if (rule.defaultScrollingColumnOrder) {
        resolved.defaultScrollingColumnOrder = rule.defaultScrollingColumnOrder;
      }
      if (rule.defaultColumnDisplay) {
        resolved.defaultColumnDisplay = rule.defaultColumnDisplay;
      }
      if (rule.defaultFullscreen) {
        resolved.defaultFullscreen = rule.defaultFullscreen;
      }
      if (rule.defaultMaximizeToEdges) {
        resolved.defaultMaximizeToEdges = rule.defaultMaximizeToEdges;
      }
      if (rule.defaultMaximize) {
        resolved.defaultMaximize = rule.defaultMaximize;
      }
      if (rule.defaultFocused) {
        resolved.defaultFocused = rule.defaultFocused;
      }
      if (rule.inheritScratchpad) {
        resolved.inheritScratchpad = rule.inheritScratchpad;
      }
      if (rule.defaultPinned) {
        resolved.defaultPinned = rule.defaultPinned;
      }
      if (rule.confinePointer) {
        resolved.confinePointer = rule.confinePointer;
      }
      if (rule.touchpadScrollFactor) {
        resolved.touchpadScrollFactor = rule.touchpadScrollFactor;
      }
      if (rule.allowShortcutsInhibit) {
        resolved.allowShortcutsInhibit = rule.allowShortcutsInhibit;
      }
      if (rule.blockCapture) {
        resolved.blockCapture = rule.blockCapture;
      }
      if (rule.blockMove) {
        resolved.blockMove = rule.blockMove;
      }
      if (rule.backgroundRender) {
        resolved.backgroundRender = rule.backgroundRender;
      }
      if (rule.focusOnActivate) {
        resolved.focusOnActivate = rule.focusOnActivate;
      }
      if (rule.windowedFullscreen) {
        resolved.windowedFullscreen = rule.windowedFullscreen;
      }
      if (rule.attachToParent) {
        resolved.attachToParent = rule.attachToParent;
      }
      if (rule.vrr) {
        resolved.vrr = rule.vrr;
      }
      if (rule.allowTearing) {
        resolved.allowTearing = rule.allowTearing;
      }
      if (rule.hdr) {
        resolved.hdr = rule.hdr;
      }
      if (rule.opacity) {
        resolved.opacity = rule.opacity;
      }
      if (rule.dimBehind) {
        resolved.dimBehind = rule.dimBehind;
      }
      if (rule.blur) {
        resolved.blur = rule.blur;
      }
      if (rule.blurPopups) {
        resolved.blurPopups = rule.blurPopups;
      }
      if (rule.blurClientRequests) {
        resolved.blurClientRequests = rule.blurClientRequests;
      }
      if (rule.blurIgnoreAlpha) {
        resolved.blurIgnoreAlpha = rule.blurIgnoreAlpha;
      }
      if (rule.blurOptimized) {
        resolved.blurOptimized = rule.blurOptimized;
      }
      if (rule.titleBar) {
        resolved.titleBar = rule.titleBar;
      }
      if (rule.titleBarButtons) {
        resolved.titleBarButtons = rule.titleBarButtons;
      }
      if (rule.titleBarHeight) {
        resolved.titleBarHeight = rule.titleBarHeight;
      }
      if (rule.titleBarFont) {
        resolved.titleBarFont = rule.titleBarFont;
      }
      if (rule.titleBarTitleAlign) {
        resolved.titleBarTitleAlign = rule.titleBarTitleAlign;
      }
      if (rule.titleBarButtonPosition) {
        resolved.titleBarButtonPosition = rule.titleBarButtonPosition;
      }
      if (rule.titleBarButtonCornerRadius) {
        resolved.titleBarButtonCornerRadius = rule.titleBarButtonCornerRadius;
      }
      if (rule.titleBarButtonSize) {
        resolved.titleBarButtonSize = rule.titleBarButtonSize;
      }
      if (rule.titleBarButtonGap) {
        resolved.titleBarButtonGap = rule.titleBarButtonGap;
      }
      if (rule.titleBarButtonPadding) {
        resolved.titleBarButtonPadding = rule.titleBarButtonPadding;
      }
      if (rule.titleBarButtonGlyph) {
        resolved.titleBarButtonGlyph = rule.titleBarButtonGlyph;
      }
      if (rule.titleBarButtonGlyphSize) {
        resolved.titleBarButtonGlyphSize = rule.titleBarButtonGlyphSize;
      }
      if (rule.titleBarButtonGlyphStroke) {
        resolved.titleBarButtonGlyphStroke = rule.titleBarButtonGlyphStroke;
      }
      if (rule.titleBarButtonBackground) {
        resolved.titleBarButtonBackground = rule.titleBarButtonBackground;
      }
      if (rule.borderColorFocused) {
        resolved.borderColorFocused = rule.borderColorFocused;
      }
      if (rule.borderColorUnfocused) {
        resolved.borderColorUnfocused = rule.borderColorUnfocused;
      }
      if (rule.borderColorOuter) {
        resolved.borderColorOuter = rule.borderColorOuter;
      }
      if (rule.titleBarBackground) {
        resolved.titleBarBackground = rule.titleBarBackground;
      }
      if (rule.titleBarBackgroundUnfocused) {
        resolved.titleBarBackgroundUnfocused = rule.titleBarBackgroundUnfocused;
      }
      if (rule.titleBarText) {
        resolved.titleBarText = rule.titleBarText;
      }
      if (rule.titleBarTextUnfocused) {
        resolved.titleBarTextUnfocused = rule.titleBarTextUnfocused;
      }
      if (rule.titleBarClose) {
        resolved.titleBarClose = rule.titleBarClose;
      }
      if (rule.titleBarCloseGlyph) {
        resolved.titleBarCloseGlyph = rule.titleBarCloseGlyph;
      }
      if (rule.titleBarCloseGlyphHover) {
        resolved.titleBarCloseGlyphHover = rule.titleBarCloseGlyphHover;
      }
      if (rule.titleBarMaximize) {
        resolved.titleBarMaximize = rule.titleBarMaximize;
      }
      if (rule.titleBarMaximizeGlyph) {
        resolved.titleBarMaximizeGlyph = rule.titleBarMaximizeGlyph;
      }
      if (rule.titleBarMaximizeGlyphHover) {
        resolved.titleBarMaximizeGlyphHover = rule.titleBarMaximizeGlyphHover;
      }
      if (rule.titleBarMinimize) {
        resolved.titleBarMinimize = rule.titleBarMinimize;
      }
      if (rule.titleBarMinimizeGlyph) {
        resolved.titleBarMinimizeGlyph = rule.titleBarMinimizeGlyph;
      }
      if (rule.titleBarMinimizeGlyphHover) {
        resolved.titleBarMinimizeGlyphHover = rule.titleBarMinimizeGlyphHover;
      }
      if (rule.borderWidth) {
        resolved.borderWidth = rule.borderWidth;
      }
      if (rule.outerBorderWidth) {
        resolved.outerBorderWidth = rule.outerBorderWidth;
      }
      if (rule.cornerRadius) {
        resolved.cornerRadius = rule.cornerRadius;
      }
      if (rule.shadow) {
        resolved.shadow = rule.shadow;
      }
      if (rule.borderEffect) {
        resolved.borderEffect = rule.borderEffect;
      }
      if (rule.borderUnfocused) {
        resolved.borderUnfocused = rule.borderUnfocused;
      }
      if (rule.backdropEffect) {
        resolved.backdropEffect = rule.backdropEffect;
      }
      if (rule.windowEffect) {
        resolved.windowEffect = rule.windowEffect;
      }
      if (rule.animationWindowsInEnabled) {
        resolved.animationWindowsInEnabled = rule.animationWindowsInEnabled;
      }
      if (rule.animationWindowsInDurationMs) {
        resolved.animationWindowsInDurationMs = rule.animationWindowsInDurationMs;
      }
      if (rule.animationWindowsInCurve) {
        resolved.animationWindowsInCurve = rule.animationWindowsInCurve;
      }
      if (rule.animationWindowsInStyle) {
        resolved.animationWindowsInStyle = rule.animationWindowsInStyle;
      }
      if (rule.animationWindowsInScale) {
        resolved.animationWindowsInScale = rule.animationWindowsInScale;
      }
      if (rule.animationWindowsOutEnabled) {
        resolved.animationWindowsOutEnabled = rule.animationWindowsOutEnabled;
      }
      if (rule.animationWindowsOutDurationMs) {
        resolved.animationWindowsOutDurationMs = rule.animationWindowsOutDurationMs;
      }
      if (rule.animationWindowsOutCurve) {
        resolved.animationWindowsOutCurve = rule.animationWindowsOutCurve;
      }
      if (rule.animationWindowsOutStyle) {
        resolved.animationWindowsOutStyle = rule.animationWindowsOutStyle;
      }
      if (rule.animationWindowsOutScale) {
        resolved.animationWindowsOutScale = rule.animationWindowsOutScale;
      }
      if (rule.animationWindowsMoveEnabled) {
        resolved.animationWindowsMoveEnabled = rule.animationWindowsMoveEnabled;
      }
      if (rule.animationWindowsMoveDurationMs) {
        resolved.animationWindowsMoveDurationMs = rule.animationWindowsMoveDurationMs;
      }
      if (rule.animationWindowsMoveCurve) {
        resolved.animationWindowsMoveCurve = rule.animationWindowsMoveCurve;
      }
      if (rule.animationWindowsResizeEnabled) {
        resolved.animationWindowsResizeEnabled = rule.animationWindowsResizeEnabled;
      }
      if (rule.animationWindowsResizeDurationMs) {
        resolved.animationWindowsResizeDurationMs = rule.animationWindowsResizeDurationMs;
      }
      if (rule.animationWindowsResizeCurve) {
        resolved.animationWindowsResizeCurve = rule.animationWindowsResizeCurve;
      }
      if (rule.animationWindowsOpacityEnabled) {
        resolved.animationWindowsOpacityEnabled = rule.animationWindowsOpacityEnabled;
      }
      if (rule.animationWindowsOpacityDurationMs) {
        resolved.animationWindowsOpacityDurationMs = rule.animationWindowsOpacityDurationMs;
      }
      if (rule.animationWindowsOpacityCurve) {
        resolved.animationWindowsOpacityCurve = rule.animationWindowsOpacityCurve;
      }
      if (rule.animationBorderEnabled) {
        resolved.animationBorderEnabled = rule.animationBorderEnabled;
      }
      if (rule.animationBorderDurationMs) {
        resolved.animationBorderDurationMs = rule.animationBorderDurationMs;
      }
      if (rule.animationBorderCurve) {
        resolved.animationBorderCurve = rule.animationBorderCurve;
      }
      if (rule.animationDimUnfocusedEnabled) {
        resolved.animationDimUnfocusedEnabled = rule.animationDimUnfocusedEnabled;
      }
      if (rule.animationDimUnfocusedDurationMs) {
        resolved.animationDimUnfocusedDurationMs = rule.animationDimUnfocusedDurationMs;
      }
      if (rule.animationDimUnfocusedCurve) {
        resolved.animationDimUnfocusedCurve = rule.animationDimUnfocusedCurve;
      }
      if (rule.animationDimUnfocusedDim) {
        resolved.animationDimUnfocusedDim = rule.animationDimUnfocusedDim;
      }
      if (rule.animationWindowsInEffect) {
        resolved.animationWindowsInEffect = rule.animationWindowsInEffect;
      }
      if (rule.animationWindowsOutEffect) {
        resolved.animationWindowsOutEffect = rule.animationWindowsOutEffect;
      }
      if (rule.animationWindowsMoveEffect) {
        resolved.animationWindowsMoveEffect = rule.animationWindowsMoveEffect;
      }
      if (rule.animationBorderEffect) {
        resolved.animationBorderEffect = rule.animationBorderEffect;
      }
      if (rule.animationDimUnfocusedEffect) {
        resolved.animationDimUnfocusedEffect = rule.animationDimUnfocusedEffect;
      }
    }
    return resolved;
  }

  void clampTitleBarStyle(Config::Appearance::TitleBar& style) {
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

  Config::Appearance::TitleBar
  resolveTitleBarStyle(const Config::Appearance::TitleBar& base, const ResolvedWindowRule& rule) {
    Config::Appearance::TitleBar style = base;
    if (rule.titleBar) {
      style.mode = *rule.titleBar;
    }
    if (rule.titleBarHeight) {
      style.height = *rule.titleBarHeight;
    }
    if (rule.titleBarFont) {
      style.font = *rule.titleBarFont;
    }
    if (rule.titleBarTitleAlign) {
      style.titleAlign = *rule.titleBarTitleAlign;
    }
    if (rule.titleBarButtonPosition) {
      style.buttonPosition = *rule.titleBarButtonPosition;
    }
    if (rule.titleBarButtonCornerRadius) {
      style.buttonCornerRadius = *rule.titleBarButtonCornerRadius;
    }
    if (rule.titleBarButtonSize) {
      style.buttonSize = *rule.titleBarButtonSize;
    }
    if (rule.titleBarButtonGap) {
      style.buttonGap = *rule.titleBarButtonGap;
    }
    if (rule.titleBarButtonPadding) {
      style.buttonPadding = *rule.titleBarButtonPadding;
    }
    if (rule.titleBarButtonGlyph) {
      style.buttonGlyph = *rule.titleBarButtonGlyph;
    }
    if (rule.titleBarButtonGlyphSize) {
      style.buttonGlyphSize = *rule.titleBarButtonGlyphSize;
    }
    if (rule.titleBarButtonGlyphStroke) {
      style.buttonGlyphStroke = *rule.titleBarButtonGlyphStroke;
    }
    if (rule.titleBarButtonBackground) {
      style.buttonBackground = *rule.titleBarButtonBackground;
    }
    if (rule.titleBarButtons) {
      style.buttons = *rule.titleBarButtons;
    }
    clampTitleBarStyle(style);
    return style;
  }

  Config::Colors::TitleBar resolveTitleBarColors(const Config::Colors::TitleBar& base, const ResolvedWindowRule& rule) {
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
    for (const auto& rule : config.layerRules) {
      if (!patternMatches(rule.namespacePatterns, layerNamespace)) {
        continue;
      }
      if (rule.matchLayer && *rule.matchLayer != layer) {
        continue;
      }
      if (rule.matchAtStartup && *rule.matchAtStartup != (uptimeMs < kStartupRuleDurationMs)) {
        continue;
      }
      if (rule.backdropEffect) {
        resolved.backdropEffect = rule.backdropEffect;
      }
      if (rule.cornerRadius) {
        resolved.cornerRadius = rule.cornerRadius;
      }
      if (rule.dimBehind) {
        resolved.dimBehind = rule.dimBehind;
      }
      if (rule.blur) {
        resolved.blur = rule.blur;
      }
      if (rule.blurPopups) {
        resolved.blurPopups = rule.blurPopups;
      }
      if (rule.ignoreAlpha) {
        resolved.ignoreAlpha = rule.ignoreAlpha;
      }
      if (rule.optimized) {
        resolved.optimized = rule.optimized;
      }
      if (rule.blockCapture) {
        resolved.blockCapture = rule.blockCapture;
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

  ResolvedLayoutConfig resolveGlobalLayout(const Config& config) {
    ResolvedLayoutConfig resolved;
    resolved.mode = config.layout.mode;
    resolved.gap = config.layout.gap;
    resolved.struts = config.layout.struts;
    resolved.extentPresets = config.layout.extentPresets;
    resolved.newExitsFullscreen = config.layout.newExitsFullscreen;
    resolved.clientMaximize = config.layout.clientMaximize;
    resolved.newFloatingPlacement = config.layout.newFloatingPlacement;
    resolved.scrolling.defaultExtentFraction = config.layout.scrolling.defaultExtentFraction;
    resolved.scrolling.underfullStrip = resolveUnderfullStrip(
        config.layout.scrolling.underfullStripAlign, config.layout.scrolling.centerUnderfullStrip,
        resolved.scrolling.underfullStrip
    );
    resolved.scrolling.centerFocused = config.layout.scrolling.centerFocused;
    resolved.scrolling.centerOnOverviewSelect = config.layout.scrolling.centerOnOverviewSelect;
    resolved.dwindle.preserveSplit = config.layout.dwindle.preserveSplit;
    resolved.dwindle.newTowardCursor = config.layout.dwindle.newTowardCursor;
    resolved.master.defaultWidthFraction = config.layout.master.defaultWidthFraction;
    resolved.master.newOnTop = config.layout.master.newOnTop;
    resolved.master.newBecomesMaster = config.layout.master.newBecomesMaster;
    resolved.master.position = config.layout.master.position;
    resolved.stacking.dropZones = config.layout.stacking.dropZones;
    resolved.stacking.dropZoneActions = config.layout.stacking.dropZoneActions;
    resolved.tabs.defaultDisplay = config.layout.tabs.defaultDisplay;
    resolved.tabs.newTabPosition = config.layout.tabs.newTabPosition;
    resolved.tabs.wrapFocus = config.layout.tabs.wrapFocus;
    resolved.tabs.scrollSwitchesTabs = config.layout.tabs.scrollSwitchesTabs;
    resolved.tabs.middleClickCloses = config.layout.tabs.middleClickCloses;
    resolved.tabs.barHeight = config.appearance.tabBar.height;
    resolved.tabs.barPosition = config.appearance.tabBar.position;
    resolved.tabs.hideWhenSingle = config.appearance.tabBar.hideWhenSingle;
    resolved.tabs.barVisible = config.appearance.tabBar.visible;
    resolved.tabs.barGap = tabBarGap(config, resolved.gap);
    // Tile spacing uses the global border width, never a window rule's, so a decoration rule cannot rearrange tiles.
    const int borderWidth = config.appearance.totalBorderWidth();
    resolved.totalGap = resolved.gap + 2 * borderWidth;
    resolved.edgePad = resolved.gap + borderWidth;
    return resolved;
  }

  ResolvedLayoutConfig resolveScratchpadLayout(const Config& config, std::string_view name) {
    ResolvedLayoutConfig resolved = resolveGlobalLayout(config);
    resolved.mode = LayoutMode::Stacking;
    if (const auto definition = std::ranges::find(config.scratchpads, name, &ScratchpadConfig::name);
        definition != config.scratchpads.end()) {
      applyWorkspaceLayoutOverrides(config, resolved, definition->layout);
    }
    return resolved;
  }

  namespace {
    ResolvedLayoutConfig resolveWorkspaceLayoutImpl(
        const Config& config, const OutputIdentity* identity, std::optional<std::string_view> name,
        std::optional<size_t> index
    ) {
      ResolvedLayoutConfig resolved = resolveGlobalLayout(config);
      const OutputRule* output = identity != nullptr ? matchingOutputRule(config, *identity) : nullptr;
      if (output != nullptr) {
        if (output->layout.mode) {
          resolved.mode = *output->layout.mode;
        }
        if (output->layout.scrolling.defaultExtentFraction) {
          resolved.scrolling.defaultExtentFraction = output->layout.scrolling.defaultExtentFraction;
        }
        if (output->layout.scrolling.underfullStripAlign) {
          resolved.scrolling.underfullStrip = *output->layout.scrolling.underfullStripAlign;
        }
        resolved.scrolling.direction = output->workspaceAxis == WorkspaceAxis::Horizontal
            ? ScrollingDirection::Vertical
            : ScrollingDirection::Horizontal;
      }
      // Apply unscoped index rules and global named rules first, then output-scoped index rules.
      for (const auto& rule : config.workspaceRules) {
        const bool indexMatch =
            rule.index && index && rule.output.empty() && static_cast<size_t>(*rule.index - 1) == *index;
        const bool nameMatch = !rule.index && name && rule.name == *name;
        if (indexMatch || nameMatch) {
          applyWorkspaceLayoutOverrides(config, resolved, rule.layout);
        }
      }
      if (identity != nullptr && index) {
        for (const auto& rule : config.workspaceRules) {
          if (rule.index
              && !rule.output.empty()
              && outputNameMatch(*identity, rule.output) != OutputNameMatch::None
              && static_cast<size_t>(*rule.index - 1) == *index) {
            applyWorkspaceLayoutOverrides(config, resolved, rule.layout);
          }
        }
      }
      return resolved;
    }
  } // namespace

  ResolvedLayoutConfig
  resolveWorkspaceLayout(const Config& config, const OutputIdentity& identity, std::string_view name, size_t index) {
    return resolveWorkspaceLayoutImpl(config, &identity, name, index);
  }

  ResolvedLayoutConfig resolveDetachedWorkspaceLayout(const Config& config, std::string_view name) {
    return resolveWorkspaceLayoutImpl(config, nullptr, name, std::nullopt);
  }

  ResolvedLayoutConfig
  resolveUnnamedWorkspaceLayout(const Config& config, const OutputIdentity& identity, size_t index) {
    return resolveWorkspaceLayoutImpl(config, &identity, std::nullopt, index);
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
    const OutputRule* rule = matchingOutputRule(config, identity);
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
