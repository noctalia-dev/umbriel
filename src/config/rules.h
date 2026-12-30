#pragma once

#include "config/outputs.h"
#include "config/title_bar.h"
#include "config/window_animation_style.h"
#include "config/window_position.h"
#include "config/workspaces.h"
#include "core/easing.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace umbriel {

  enum class ContentType {
    None,
    Photo,
    Video,
    Game,
  };

  constexpr std::string_view contentTypeName(ContentType type) {
    switch (type) {
    case ContentType::None:
      return "none";
    case ContentType::Photo:
      return "photo";
    case ContentType::Video:
      return "video";
    case ContentType::Game:
      return "game";
    }
    return "none";
  }

  // Window state the `match.is_*` selectors test. Every field is a live
  // property, so a change to any of them re-selects a window's rules.
  struct WindowRuleState {
    bool focused = false;
    bool floating = false;
    bool fullscreen = false;
    bool maximized = false;
    bool maximizedToEdges = false;
    bool pinned = false;
    bool scratchpad = false;
    bool alone = false;
    // Stricter than alone: floating windows are included.
    bool onlyWindow = false;
    // The client named a parent window for it.
    bool dialog = false;
    // A live image-copy session reads this window's capture source: a window screencast or screenshot.
    bool castTarget = false;
    std::optional<LayoutMode> layout = std::nullopt;
    // Owned because cached rule states must survive workspace renames. Anonymous labels are not names.
    std::optional<std::string> workspaceName = std::nullopt;
    std::optional<size_t> workspaceIndex = std::nullopt; // one-based position on the current output

    bool operator==(const WindowRuleState& other) const = default;
  };

  // The alternatives of one selector, written as a single string or as an array of them; a value matches when any one
  // of them matches it. The regexes are derived, so equality is decided by the patterns alone.
  struct RegexPatterns {
    std::vector<std::string> patterns;
    std::vector<std::regex> regexes;

    // Throws `std::regex_error` on a pattern that does not compile, for the caller to report.
    RegexPatterns& add(std::string pattern) {
      regexes.emplace_back(pattern);
      patterns.push_back(std::move(pattern));
      return *this;
    }
    // A list with no pattern, or only an empty one, places no constraint.
    bool constrains() const {
      return std::ranges::any_of(patterns, [](const std::string& pattern) { return !pattern.empty(); });
    }
    bool operator==(const RegexPatterns& other) const { return patterns == other.patterns; }
  };

  // Which windows a [[window_rule]] selects.
  struct WindowRuleMatch {
    RegexPatterns appIdPatterns;
    RegexPatterns titlePatterns;
    // The title the window mapped with.
    RegexPatterns initialTitlePatterns;
    RegexPatterns xdgTagPatterns;
    // The output the window is on or about to open on: connector name or "<make> <model> <serial>" descriptor.
    RegexPatterns outputPatterns;
    std::optional<WorkspaceReference> matchWorkspace;
    // The `sandbox_engine` of the wp_security_context_v1 the window's client connected through. Set by whoever created
    // the restricted socket, so the client cannot change it; a client outside any security context never matches.
    RegexPatterns sandboxEnginePatterns;
    std::optional<ContentType> matchContentType;
    std::vector<LayoutMode> matchLayouts;
    std::optional<bool> matchFocused;
    std::optional<bool> matchFloating;
    std::optional<bool> matchFullscreen;
    std::optional<bool> matchMaximized;
    std::optional<bool> matchMaximizedToEdges;
    std::optional<bool> matchPinned;
    std::optional<bool> matchScratchpad;
    std::optional<bool> matchAlone;
    std::optional<bool> matchOnlyWindow;
    std::optional<bool> matchDialog;
    std::optional<bool> matchCastTarget;
    std::optional<bool> matchAtStartup;
    bool operator==(const WindowRuleMatch&) const = default;
  };

  // What window rules set. Resolving merges the settings of every matching rule, last writer wins per field.
  struct ResolvedWindowRule {
    std::optional<std::string> defaultOutput;
    std::optional<bool> defaultFloating;
    std::optional<int> defaultFloatingWidthPx;
    std::optional<int> defaultFloatingHeightPx;
    std::optional<double> defaultFloatingWidth;
    std::optional<double> defaultFloatingHeight;
    std::optional<WindowPosition> defaultPosition;
    std::optional<int> defaultScrollingExtentPx;
    std::optional<double> defaultScrollingExtent;
    std::optional<WorkspaceReference> defaultWorkspace;
    std::optional<std::string> defaultScratchpad;
    std::optional<std::string> defaultScrollingColumn;
    std::optional<int> defaultScrollingColumnOrder;
    std::optional<ColumnDisplay> defaultColumnDisplay;
    std::optional<bool> defaultFullscreen;
    std::optional<bool> defaultMaximizeToEdges;
    std::optional<bool> defaultMaximize;
    std::optional<bool> defaultFocused;
    std::optional<bool> inheritScratchpad;
    std::optional<bool> defaultPinned;
    std::optional<bool> focusOnActivate;
    // Client fullscreen requests keep the normal window geometry; compositor fullscreen actions remain unchanged.
    std::optional<bool> windowedFullscreen;
    // Lets a modal dialog hang on its parent's frame (true, the default) or opens it as an ordinary window (false).
    std::optional<bool> attachToParent;
    std::optional<bool> confinePointer;
    // Multiplies touchpad scrolling sent to matching windows, on top of `[input.touchpad] scroll_factor`.
    std::optional<double> touchpadScrollFactor;
    // Whether matching windows may activate client-requested keyboard shortcut inhibition (true by default).
    std::optional<bool> allowShortcutsInhibit;
    // Keep a hidden window unsuspended and pace its frame callbacks at its output's refresh rate, for clients whose
    // non-rendering work stalls without them.
    std::optional<bool> backgroundRender;
    std::optional<bool> blockCapture;
    std::optional<bool> blockMove;
    std::optional<VrrMode> vrr;
    // Overrides the client's tearing-control hint. Omitted follows the hint,
    // true forces async preference, and false vetoes it.
    std::optional<bool> allowTearing;
    std::optional<HdrMode> hdr;
    std::optional<double> dimBehind;
    std::optional<double> opacity; // 0.0-1.0
    std::optional<bool> blur;
    std::optional<bool> blurPopups;
    std::optional<bool> blurClientRequests;
    std::optional<double> blurIgnoreAlpha;
    std::optional<bool> blurOptimized;
    std::optional<TitleBarMode> titleBar;
    // Overrides [appearance.title_bar] buttons, read from the title outward.
    std::optional<std::vector<TitleBarButton>> titleBarButtons;
    // Overrides the remaining [appearance.title_bar] fields for windows this rule matches.
    std::optional<int> titleBarHeight;
    std::optional<std::string> titleBarFont;
    std::optional<TitleAlign> titleBarTitleAlign;
    std::optional<TitleBarButtonSide> titleBarButtonPosition;
    std::optional<int> titleBarButtonCornerRadius;
    std::optional<int> titleBarButtonSize;
    std::optional<int> titleBarButtonGap;
    std::optional<int> titleBarButtonPadding;
    std::optional<TitleBarButtonGlyph> titleBarButtonGlyph;
    std::optional<int> titleBarButtonGlyphSize;
    std::optional<double> titleBarButtonGlyphStroke;
    std::optional<bool> titleBarButtonBackground;
    // Overrides [colors.border] for windows this rule matches.
    std::optional<std::array<float, 4>> borderColorFocused;
    std::optional<std::array<float, 4>> borderColorUnfocused;
    std::optional<std::array<float, 4>> borderColorOuter;
    // Overrides [colors.title_bar] for windows this rule matches.
    std::optional<std::array<float, 4>> titleBarBackground;
    std::optional<std::array<float, 4>> titleBarBackgroundUnfocused;
    std::optional<std::array<float, 4>> titleBarText;
    std::optional<std::array<float, 4>> titleBarTextUnfocused;
    std::optional<std::array<float, 4>> titleBarClose;
    std::optional<std::array<float, 4>> titleBarCloseGlyph;
    std::optional<std::array<float, 4>> titleBarCloseGlyphHover;
    std::optional<std::array<float, 4>> titleBarMaximize;
    std::optional<std::array<float, 4>> titleBarMaximizeGlyph;
    std::optional<std::array<float, 4>> titleBarMaximizeGlyphHover;
    std::optional<std::array<float, 4>> titleBarMinimize;
    std::optional<std::array<float, 4>> titleBarMinimizeGlyph;
    std::optional<std::array<float, 4>> titleBarMinimizeGlyphHover;
    // Override [appearance] border_width, outer_border_width, corner_radius, and shadow.enabled for windows this rule
    // matches.
    std::optional<int> borderWidth;
    std::optional<int> outerBorderWidth;
    std::optional<int> cornerRadius;
    std::optional<bool> shadow;
    // Override [effects] defaults for matching windows. "off" disables the selected effect.
    std::optional<std::string> borderEffect;
    std::optional<bool> borderUnfocused;
    std::optional<std::string> windowEffect;
    std::optional<std::string> backdropEffect;
    // Override [animation] events for windows this rule matches; an unset knob keeps the event's global value. These
    // resolve for this window's own transitions, never for reflow or other multi-window timelines.
    std::optional<bool> animationWindowsInEnabled;
    std::optional<int> animationWindowsInDurationMs;
    std::optional<AnimationCurve> animationWindowsInCurve;
    std::optional<WindowAnimationStyle> animationWindowsInStyle;
    std::optional<double> animationWindowsInScale;
    std::optional<bool> animationWindowsOutEnabled;
    std::optional<int> animationWindowsOutDurationMs;
    std::optional<AnimationCurve> animationWindowsOutCurve;
    std::optional<WindowAnimationStyle> animationWindowsOutStyle;
    std::optional<double> animationWindowsOutScale;
    std::optional<bool> animationWindowsMoveEnabled;
    std::optional<int> animationWindowsMoveDurationMs;
    std::optional<AnimationCurve> animationWindowsMoveCurve;
    std::optional<bool> animationWindowsResizeEnabled;
    std::optional<int> animationWindowsResizeDurationMs;
    std::optional<AnimationCurve> animationWindowsResizeCurve;
    std::optional<bool> animationWindowsOpacityEnabled;
    std::optional<int> animationWindowsOpacityDurationMs;
    std::optional<AnimationCurve> animationWindowsOpacityCurve;
    std::optional<bool> animationBorderEnabled;
    std::optional<int> animationBorderDurationMs;
    std::optional<AnimationCurve> animationBorderCurve;
    std::optional<bool> animationDimUnfocusedEnabled;
    std::optional<int> animationDimUnfocusedDurationMs;
    std::optional<AnimationCurve> animationDimUnfocusedCurve;
    std::optional<double> animationDimUnfocusedDim;
    // Override the [animation] event's custom shader; "" clears the global selection.
    std::optional<std::string> animationWindowsInEffect;
    std::optional<std::string> animationWindowsOutEffect;
    std::optional<std::string> animationWindowsMoveEffect;
    std::optional<std::string> animationBorderEffect;
    std::optional<std::string> animationDimUnfocusedEffect;
    bool operator==(const ResolvedWindowRule&) const = default;
  };

  struct WindowRule : WindowRuleMatch, ResolvedWindowRule {
    bool operator==(const WindowRule&) const = default;
  };

  // The layer-shell layers a `[[layer_rule]]` can select with `match.layer`.
  enum class LayerShellLayer {
    Background,
    Bottom,
    Top,
    Overlay,
  };

  // Which layer surfaces a [[layer_rule]] selects.
  struct LayerRuleMatch {
    RegexPatterns namespacePatterns;
    std::optional<LayerShellLayer> matchLayer;
    std::optional<bool> matchAtStartup;
    bool operator==(const LayerRuleMatch&) const = default;
  };

  // What layer rules set, merged as window rules are.
  struct ResolvedLayerRule {
    std::optional<std::string> backdropEffect;
    std::optional<int> cornerRadius;
    std::optional<bool> blur;
    std::optional<bool> blurPopups;
    std::optional<double> dimBehind;
    std::optional<double> ignoreAlpha;
    std::optional<bool> optimized;
    std::optional<bool> blockCapture;
    bool operator==(const ResolvedLayerRule&) const = default;
  };

  struct LayerRule : LayerRuleMatch, ResolvedLayerRule {
    bool operator==(const LayerRule&) const = default;
  };

  // Grants extra globals to security-context clients whose metadata matches.
  // Additive only: the base allowed set cannot be narrowed from configuration.
  struct SecurityContextRule {
    RegexPatterns sandboxEnginePatterns;
    RegexPatterns appIdPatterns;
    std::vector<std::string> allowGlobals;
    bool operator==(const SecurityContextRule&) const = default;
  };

} // namespace umbriel
