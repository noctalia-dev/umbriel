#pragma once
#include "config/config_diag.h"
#include "config/effects.h"
#include "config/keybind_parse.h"
#include "config/layout.h"
#include "config/title_bar.h"
#include "config/value_parse.h"
#include "config/window_animation_style.h"
#include "config/window_position.h"
#include "config/window_region.h"
#include "core/easing.h"
#include "core/spring.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace umbriel {

  bool nestedSession();
  void setNestedSession(bool nested);

  struct ConfigReloadResult;

  // Direction along which an output's workspaces are arranged. Scrolling layouts
  // always scroll perpendicular to it.
  enum class WorkspaceAxis {
    Vertical,
    Horizontal,
  };

  enum class TitleBarMode : uint8_t { On, Negotiated, Forced, Off };

  enum class TitleBarButtonGlyph : uint8_t { Always, Hover, Never };

  enum class RegionModifier : uint32_t { None, Super, Ctrl, Alt, Shift, Space };

  enum class ModifierKey {
    Super,
    Alt,
    Control,
    Shift,
  };

  // Which kinds of joining window are allowed to push a fullscreen window out of
  // fullscreen (new_exits_fullscreen). A bitmask so any combination is expressible.
  enum class FullscreenExitScope : uint8_t {
    None = 0,
    Tiled = 1 << 0,
    Floating = 1 << 1,
    Pinned = 1 << 2,
    All = Tiled | Floating | Pinned,
  };

  // Which maximize state a tiled or stacking window's own maximize request enters (client_maximize).
  enum class ClientMaximize : uint8_t {
    Column,
    Edges,
  };

  // Initial placement for a newly mapped floating window (new_floating_placement).
  enum class NewFloatingPlacement : uint8_t {
    Center,
    Cursor,
    Random,
    Remaining,
  };

  // What a drop zone does with the window it catches (layout.stacking.drop_zone_actions).
  enum class DropZoneAction : uint8_t {
    // The window takes the zone's region: a half on an edge, a quarter in a corner.
    Region,
    // The window maximizes instead of taking a region.
    Maximize,
    // The window maximizes to the edges instead of taking a region.
    Edges,
    // The zone catches nothing.
    None,
  };

  // What each drop zone does, by region. The members are the region names; a region the
  // config does not mention stays unset and keeps the default.
  struct DropZoneActions {
    std::optional<DropZoneAction> left;
    std::optional<DropZoneAction> right;
    std::optional<DropZoneAction> top;
    std::optional<DropZoneAction> bottom;
    std::optional<DropZoneAction> topLeft;
    std::optional<DropZoneAction> topRight;
    std::optional<DropZoneAction> bottomLeft;
    std::optional<DropZoneAction> bottomRight;
    // The action of the region a pointer hit. An unset region keeps the default.
    DropZoneAction forRegion(WindowRegion region) const;
    bool operator==(const DropZoneActions&) const = default;
  };

  // The action members, in region order, so a resolution walks them all.
  inline constexpr std::array<std::optional<DropZoneAction> DropZoneActions::*, kWindowRegionCount>
      kDropZoneActionMembers{
          &DropZoneActions::left,       &DropZoneActions::right,       &DropZoneActions::top,
          &DropZoneActions::bottom,     &DropZoneActions::topLeft,     &DropZoneActions::topRight,
          &DropZoneActions::bottomLeft, &DropZoneActions::bottomRight,
  };

  // How a tab bar meets its window.
  enum class TabBarAttach : uint8_t {
    // Apart from it, by the bar's gap.
    None,
    // Against the outside of its border, with a straight seam.
    Joined,
    // Inside its border, which runs around both.
    Framed,
  };

  // What a tab bar does with more tabs than its max_tabs.
  enum class TabOverflow : uint8_t {
    // Keep the slots at their size and scroll the strip.
    Scroll,
    // Narrow the slots until every tab fits.
    Shrink,
  };

  enum class WorkspaceAnimationStyle : uint8_t { Slide, Reveal };

  enum class SwitcherStyle : uint8_t { Carousel, Grid, Compact, Icons };

  // Curve used for rounded corners across surfaces, borders, shadows, and effects.
  enum class CornerShape : uint8_t {
    Smooth,
    Circular,
  };

  struct AccelProfile {
    enum class Kind {
      Flat,
      Adaptive,
      Custom,
    } kind = Kind::Flat;
    double step = 0.0;
    std::vector<double> points;
    bool operator==(const AccelProfile&) const = default;
  };

  // Per-workspace layout overrides (all optional → inherit Config::Layout).
  struct WorkspaceLayoutOverrides {
    std::optional<LayoutMode> mode;
    std::optional<int> gap;
    LayoutStrutOverrides struts;
    std::optional<std::vector<double>> extentPresets;
    std::optional<FullscreenExitScope> newExitsFullscreen;
    std::optional<ClientMaximize> clientMaximize;
    std::optional<NewFloatingPlacement> newFloatingPlacement;
    struct Scrolling {
      std::optional<double> defaultExtentFraction;
      std::optional<bool> centerUnderfullStrip;
      std::optional<UnderfullStripAlign> underfullStripAlign;
      std::optional<CenterFocusedColumn> centerFocused;
      std::optional<bool> centerOnOverviewSelect;
      bool operator==(const Scrolling&) const = default;
    } scrolling;
    struct Dwindle {
      std::optional<bool> preserveSplit;
      std::optional<bool> newTowardCursor;
      bool operator==(const Dwindle&) const = default;
    } dwindle;
    struct Master {
      std::optional<double> defaultWidthFraction;
      std::optional<bool> newOnTop;
      std::optional<bool> newBecomesMaster;
      std::optional<MasterPosition> position;
      bool operator==(const Master&) const = default;
    } master;
    struct Stacking {
      std::optional<bool> dropZones;
      DropZoneActions dropZoneActions;
      bool operator==(const Stacking&) const = default;
    } stacking;
    struct Tabs {
      std::optional<ColumnDisplay> defaultDisplay;
      std::optional<NewTabPosition> newTabPosition;
      std::optional<bool> wrapFocus;
      std::optional<bool> scrollSwitchesTabs;
      std::optional<bool> middleClickCloses;
      bool operator==(const Tabs&) const = default;
    } tabs;

    bool operator==(const WorkspaceLayoutOverrides&) const = default;
  };

  enum class CrossOutputSwitch : std::uint8_t {
    Focus,
    Pull,
  };

  enum class WorkspaceOrigin : std::uint8_t {
    Anonymous,
    Declared,
    RuntimeNamed,
    // The lowest free global number a "global" output takes when it has no workspace of its own; replaced by the
    // next workspace to arrive while still empty.
    Fallback,
  };

  // Rule parsed from a [[workspace]] entry. Exactly one of `name` or `index`
  // is set. A `name` entry declares or customizes a globally unique named
  // workspace; an `index` entry applies layout overrides to a 1-based position.
  struct WorkspaceConfig {
    std::string name;
    std::string output;       // output scope for `index` rules
    std::string homeOutput;   // optional home output for `name` rules
    std::optional<int> index; // optional 1-based position selector
    std::optional<bool> persistent;
    std::optional<int> order;
    std::optional<bool> blockCapture;
    WorkspaceLayoutOverrides layout;
    bool operator==(const WorkspaceConfig&) const = default;
  };

  // Canonical session-wide declaration for a named workspace, merged from
  // `[output.*] workspaces = [...]` and `[[workspace]]` name entries.
  struct DeclaredWorkspace {
    std::string name;
    std::string homeOutput; // empty = unhomed
    bool persistent = true;
    int order = 0;
    bool operator==(const DeclaredWorkspace&) const = default;
  };

  // How a live workspace came to exist and what keeps it: `order` and `homeOutput` only apply to named ones.
  struct WorkspaceDeclaration {
    WorkspaceOrigin origin = WorkspaceOrigin::Anonymous;
    bool persistent = false;
    std::string homeOutput; // empty = unhomed
    std::optional<int> order;
  };

  // The scratchpad Umbriel provides when the configuration defines none; a wordless scratchpad action addresses it
  // too.
  inline constexpr std::string_view kImplicitScratchpad = "default";

  // A user-defined scratchpad. An empty list means Umbriel provides the implicit scratchpad
  // `kImplicitScratchpad` instead.
  struct ScratchpadConfig {
    std::string name;
    std::string spawnWhenEmpty;
    bool hideWhenEmpty = false;
    bool proportionalSize = false;
    // A shown pad holds its output's pointer and keyboard, and leaves when a window behind it would get them.
    bool modal = true;
    // A shown pad stays up when its output switches workspace.
    bool sticky = false;
    // Launches made while the pad is shown join it.
    bool captureLaunches = true;
    // Layout overrides as in [[workspace]]. Without `mode` the pad uses stacking, not the global [layout] mode.
    WorkspaceLayoutOverrides layout{};
    bool operator==(const ScratchpadConfig&) const = default;
  };

  // Fully resolved layout config. Owned by each Workspace.
  struct ResolvedLayoutConfig {
    LayoutMode mode = LayoutMode::Scrolling;
    int gap = 8;
    LayoutStruts struts;
    std::vector<double> extentPresets{1.0 / 3, 0.5, 2.0 / 3};
    FullscreenExitScope newExitsFullscreen = FullscreenExitScope::None;
    ClientMaximize clientMaximize = ClientMaximize::Column;
    NewFloatingPlacement newFloatingPlacement = NewFloatingPlacement::Center;
    struct Scrolling {
      std::optional<double> defaultExtentFraction;
      UnderfullStripAlign underfullStrip = UnderfullStripAlign::Center;
      CenterFocusedColumn centerFocused = CenterFocusedColumn::Never;
      bool centerOnOverviewSelect = false;
      // Axis-agnostic layout state is preserved when config reload changes direction.
      ScrollingDirection direction = ScrollingDirection::Horizontal;
      bool operator==(const Scrolling&) const = default;
    } scrolling;
    struct Dwindle {
      bool preserveSplit = false;
      bool newTowardCursor = false;
      bool operator==(const Dwindle&) const = default;
    } dwindle;
    struct Master {
      double defaultWidthFraction = 0.55;
      bool newOnTop = true;
      bool newBecomesMaster = false;
      MasterPosition position = MasterPosition::Left;
      bool operator==(const Master&) const = default;
    } master;
    struct Stacking {
      bool dropZones = true;
      DropZoneActions dropZoneActions;
      bool operator==(const Stacking&) const = default;
    } stacking;
    struct Tabs {
      ColumnDisplay defaultDisplay = ColumnDisplay::Normal;
      NewTabPosition newTabPosition = NewTabPosition::End;
      bool wrapFocus = true;
      bool scrollSwitchesTabs = true;
      bool middleClickCloses = false;
      // Derived from [appearance.tab_bar]; set by resolve function. The bar's space is part of the layout.
      int barHeight = 24;
      // [appearance.tab_bar] gap, or the layout gap when that is -1; none when the bar is attached.
      int barGap = 8;
      TabBarPosition barPosition = TabBarPosition::Top;
      bool hideWhenSingle = false;
      // Whether bars are drawn unless a group says otherwise.
      bool barVisible = true;
      bool operator==(const Tabs&) const = default;
    } tabs;
    // Derived from gap + appearance border widths; set by resolve function.
    int totalGap = 0; // gap + 2 * totalBorderWidth
    int edgePad = 0;  // gap + totalBorderWidth
    bool operator==(const ResolvedLayoutConfig&) const = default;
  };

  // Resolved workspace entry for a specific output. Anonymous entries use
  // their current one-based position as the protocol label; `named` keeps an
  // explicit configured name stable across inventory reconciliation.
  struct ResolvedWorkspace {
    std::string name;
    bool named = false;
    ResolvedLayoutConfig layout;
    bool operator==(const ResolvedWorkspace&) const = default;
  };
  struct ResolvedWorkspaceSet {
    bool dynamic = false;
    bool global = false;
    size_t omittedNamed = 0;
    std::vector<ResolvedWorkspace> workspaces;
    bool operator==(const ResolvedWorkspaceSet&) const = default;
  };
  enum class VrrMode {
    Disabled,
    Always,
    Fullscreen,
    // Like Fullscreen, but counts fullscreen windows on every workspace of the output, not only the active one.
    FullscreenAny,
  };

  // Whether a keyboard layout change applies to the whole session or only to the
  // surface that was focused when it happened.
  enum class TrackLayout : uint8_t {
    Global,
    Window,
  };

  // How the pointer moves keyboard focus. Sloppy focuses the window under a moving pointer only when it differs from
  // the window the pointer was last over, so focus given elsewhere stays until the pointer reaches another window.
  // Always focuses the window under the pointer on every motion. Neither changes focus while the pointer is still.
  enum class FollowsMouse : uint8_t {
    Off,
    Sloppy,
    Always,
  };

  // How a touchpad device turns motion into scroll events: two fingers anywhere on the surface, or along
  // its edges. `none` disables scrolling. Device support varies; unset keeps the device's libinput default.
  enum class ScrollMethod : uint8_t {
    TwoFinger,
    Edge,
    None,
  };

  // How a touchpad turns a physical press into a button: soft button areas along
  // the bottom edge, or the finger count at press time.
  enum class ClickMethod : uint8_t {
    ButtonAreas,
    ClickFinger,
  };

  // Which buttons one-, two-, and three-finger taps produce.
  enum class TapButtonMap : uint8_t {
    LeftRightMiddle,
    LeftMiddleRight,
  };

  enum class DragLock : uint8_t {
    Off,
    Timeout,
    Sticky,
  };

  // What a touchpad swipe in one direction drives. Workspaces switches along the workspace axis and scrolls the strip
  // across it; the overview values open that overview mode.
  enum class SwipeAction : uint8_t {
    None,
    Workspaces,
    Overview,
    OverviewSpread,
  };

  enum class WindowDragToggle : uint8_t {
    None,
    Floating,
    Pinned,
  };

  // What a second Mod+right-click on the same window does; "none" disables the
  // gesture and keeps the button a pure resize drag.
  enum class ModRightDoubleClick : uint8_t {
    None,
    Maximize,
  };

  enum class HdrMode {
    Off,
    On,
    Auto,
    Fullscreen,
  };
  enum class SdrTransfer {
    Gamma22,
    Srgb,
  };
  // SDR content policy for a characterized panel. `Native` stages no SDR
  // output transform at all (pixels stay as they are without a profile);
  // `Srgb` maps untagged SDR from sRGB into the panel's colorimetry.
  enum class SdrGamut {
    Srgb,
    Native,
  };
  constexpr std::string_view hdrModeName(HdrMode mode) {
    switch (mode) {
    case HdrMode::Off:
      return "off";
    case HdrMode::On:
      return "on";
    case HdrMode::Auto:
      return "auto";
    case HdrMode::Fullscreen:
      return "fullscreen";
    }
    return "off";
  }
  constexpr bool vrrEnabled(VrrMode mode, bool fullscreen) {
    return mode == VrrMode::Always || ((mode == VrrMode::Fullscreen || mode == VrrMode::FullscreenAny) && fullscreen);
  }
  constexpr bool hdrEnabled(HdrMode mode, bool fullscreen, bool autoEligible) {
    return mode == HdrMode::On
        || (mode == HdrMode::Auto && autoEligible)
        || (mode == HdrMode::Fullscreen && fullscreen);
  }
  constexpr bool effectiveVrrEnabled(
      VrrMode outputMode, bool outputFullscreen, std::optional<VrrMode> windowMode, bool windowFullscreen
  ) {
    return windowMode ? vrrEnabled(*windowMode, windowFullscreen) : vrrEnabled(outputMode, outputFullscreen);
  }
  constexpr bool tearingEnabled(bool outputAllowed, std::optional<bool> windowOverride, bool clientHintAsync) {
    return outputAllowed && windowOverride.value_or(clientHintAsync);
  }
  struct OutputRule {
    std::string name;
    // False powers the monitor off, removes it from the layout, and hides its
    // workspaces from the desktop. Content is preserved while disabled.
    bool enabled = true;
    std::optional<OutputMode> mode;
    std::optional<std::array<int, 2>> position;
    std::optional<double> scale;
    std::optional<int> transform;
    VrrMode vrr = VrrMode::Disabled;
    bool focusAtStartup = false;
    // Global safety gate. Even a client async hint or a window-rule override
    // cannot request tearing unless the owning output enables it.
    bool allowTearing = false;
    // Allow eligible fullscreen buffers to bypass composition on this output.
    bool directScanout = true;
    HdrMode hdr = HdrMode::Off;
    float sdrWhite = 203.0F;
    SdrTransfer sdrTransfer = SdrTransfer::Gamma22;
    // Panel characterization for SDR gamut limiting: "none", "edid", or a path
    // to an ICC matrix-shaper display profile. The bytes are parsed at apply
    // time and an unreadable path falls back to "edid". The mtime stamps the
    // rule so a reload of an edited profile re-reads it (change detection and
    // the characterization cache both key on it).
    std::string colorProfile = "none";
    std::int64_t colorProfileMtime = 0;
    SdrGamut sdrGamut = SdrGamut::Native;
    std::optional<std::string> screenEffect;     // "off" disables the default
    std::optional<std::string> screenCastEffect; // "off" disables effects.screen_cast here
    // Render bit depth for SDR output: 8 (default) or 10 for 10-bit SDR.
    int bitDepth = 8;
    struct GlobalWorkspaces {
      bool operator==(const GlobalWorkspaces&) const = default;
    };
    // Explicit workspace inventory. A count creates anonymous positional
    // members, a string list declares globally unique named workspaces homed on
    // this output (with global mode), and "global" gives every workspace on the
    // output a global name. Omitted is dynamic.
    using WorkspaceInventory = std::variant<size_t, std::vector<std::string>, GlobalWorkspaces>;
    std::optional<WorkspaceInventory> workspaces;
    // Smallest workspace count a dynamic output keeps. Rejected alongside an
    // explicit inventory, which already states an exact count.
    int minWorkspaces = 1;
    // Wrap a workspace step around the ends of the inventory instead of stopping
    // there: workspace-next/previous and the window and column move variants that
    // name a step.
    bool cyclicWorkspaces = false;
    // Direction this output's workspaces are arranged along. Scrolling layouts on
    // it scroll perpendicular to this.
    WorkspaceAxis workspaceAxis = WorkspaceAxis::Vertical;
    struct Layout {
      // Layout mode inherited by workspaces on this output.
      std::optional<LayoutMode> mode;
      struct Scrolling {
        // Initial strip-axis extent inherited by workspaces on this output.
        std::optional<double> defaultExtentFraction;
        std::optional<UnderfullStripAlign> underfullStripAlign;
        bool operator==(const Scrolling&) const = default;
      } scrolling;
      bool operator==(const Layout&) const = default;
    } layout;
    bool operator==(const OutputRule&) const = default;
  };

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

  struct WindowRule {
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

    // See RegexPatterns: the regexes are derived from the patterns, so equality compares the patterns alone.
    bool operator==(const WindowRule& other) const {
      return appIdPatterns == other.appIdPatterns
          && titlePatterns == other.titlePatterns
          && initialTitlePatterns == other.initialTitlePatterns
          && xdgTagPatterns == other.xdgTagPatterns
          && outputPatterns == other.outputPatterns
          && matchWorkspace == other.matchWorkspace
          && sandboxEnginePatterns == other.sandboxEnginePatterns
          && matchContentType == other.matchContentType
          && matchLayouts == other.matchLayouts
          && matchFocused == other.matchFocused
          && matchFloating == other.matchFloating
          && matchFullscreen == other.matchFullscreen
          && matchMaximized == other.matchMaximized
          && matchMaximizedToEdges == other.matchMaximizedToEdges
          && matchPinned == other.matchPinned
          && matchScratchpad == other.matchScratchpad
          && matchAlone == other.matchAlone
          && matchOnlyWindow == other.matchOnlyWindow
          && matchDialog == other.matchDialog
          && matchCastTarget == other.matchCastTarget
          && matchAtStartup == other.matchAtStartup
          && defaultOutput == other.defaultOutput
          && defaultFloating == other.defaultFloating
          && defaultFloatingWidthPx == other.defaultFloatingWidthPx
          && defaultFloatingHeightPx == other.defaultFloatingHeightPx
          && defaultFloatingWidth == other.defaultFloatingWidth
          && defaultFloatingHeight == other.defaultFloatingHeight
          && defaultPosition == other.defaultPosition
          && defaultScrollingExtentPx == other.defaultScrollingExtentPx
          && defaultScrollingExtent == other.defaultScrollingExtent
          && defaultWorkspace == other.defaultWorkspace
          && defaultScratchpad == other.defaultScratchpad
          && defaultScrollingColumn == other.defaultScrollingColumn
          && defaultScrollingColumnOrder == other.defaultScrollingColumnOrder
          && defaultColumnDisplay == other.defaultColumnDisplay
          && defaultFullscreen == other.defaultFullscreen
          && defaultMaximizeToEdges == other.defaultMaximizeToEdges
          && defaultMaximize == other.defaultMaximize
          && defaultFocused == other.defaultFocused
          && defaultPinned == other.defaultPinned
          && focusOnActivate == other.focusOnActivate
          && windowedFullscreen == other.windowedFullscreen
          && attachToParent == other.attachToParent
          && confinePointer == other.confinePointer
          && touchpadScrollFactor == other.touchpadScrollFactor
          && allowShortcutsInhibit == other.allowShortcutsInhibit
          && backgroundRender == other.backgroundRender
          && blockCapture == other.blockCapture
          && blockMove == other.blockMove
          && vrr == other.vrr
          && allowTearing == other.allowTearing
          && hdr == other.hdr
          && dimBehind == other.dimBehind
          && opacity == other.opacity
          && blur == other.blur
          && blurPopups == other.blurPopups
          && blurClientRequests == other.blurClientRequests
          && blurIgnoreAlpha == other.blurIgnoreAlpha
          && blurOptimized == other.blurOptimized
          && titleBar == other.titleBar
          && titleBarButtons == other.titleBarButtons
          && titleBarHeight == other.titleBarHeight
          && titleBarFont == other.titleBarFont
          && titleBarTitleAlign == other.titleBarTitleAlign
          && titleBarButtonPosition == other.titleBarButtonPosition
          && titleBarButtonCornerRadius == other.titleBarButtonCornerRadius
          && titleBarButtonSize == other.titleBarButtonSize
          && titleBarButtonGap == other.titleBarButtonGap
          && titleBarButtonPadding == other.titleBarButtonPadding
          && titleBarButtonGlyph == other.titleBarButtonGlyph
          && titleBarButtonGlyphSize == other.titleBarButtonGlyphSize
          && titleBarButtonGlyphStroke == other.titleBarButtonGlyphStroke
          && titleBarButtonBackground == other.titleBarButtonBackground
          && borderColorFocused == other.borderColorFocused
          && borderColorUnfocused == other.borderColorUnfocused
          && borderColorOuter == other.borderColorOuter
          && titleBarBackground == other.titleBarBackground
          && titleBarBackgroundUnfocused == other.titleBarBackgroundUnfocused
          && titleBarText == other.titleBarText
          && titleBarTextUnfocused == other.titleBarTextUnfocused
          && titleBarClose == other.titleBarClose
          && titleBarCloseGlyph == other.titleBarCloseGlyph
          && titleBarCloseGlyphHover == other.titleBarCloseGlyphHover
          && titleBarMaximize == other.titleBarMaximize
          && titleBarMaximizeGlyph == other.titleBarMaximizeGlyph
          && titleBarMaximizeGlyphHover == other.titleBarMaximizeGlyphHover
          && titleBarMinimize == other.titleBarMinimize
          && titleBarMinimizeGlyph == other.titleBarMinimizeGlyph
          && titleBarMinimizeGlyphHover == other.titleBarMinimizeGlyphHover
          && borderWidth == other.borderWidth
          && outerBorderWidth == other.outerBorderWidth
          && cornerRadius == other.cornerRadius
          && shadow == other.shadow
          && borderEffect == other.borderEffect
          && borderUnfocused == other.borderUnfocused
          && windowEffect == other.windowEffect
          && backdropEffect == other.backdropEffect
          && animationWindowsInEnabled == other.animationWindowsInEnabled
          && animationWindowsInDurationMs == other.animationWindowsInDurationMs
          && animationWindowsInCurve == other.animationWindowsInCurve
          && animationWindowsInStyle == other.animationWindowsInStyle
          && animationWindowsInScale == other.animationWindowsInScale
          && animationWindowsOutEnabled == other.animationWindowsOutEnabled
          && animationWindowsOutDurationMs == other.animationWindowsOutDurationMs
          && animationWindowsOutCurve == other.animationWindowsOutCurve
          && animationWindowsOutStyle == other.animationWindowsOutStyle
          && animationWindowsOutScale == other.animationWindowsOutScale
          && animationWindowsMoveEnabled == other.animationWindowsMoveEnabled
          && animationWindowsMoveDurationMs == other.animationWindowsMoveDurationMs
          && animationWindowsMoveCurve == other.animationWindowsMoveCurve
          && animationWindowsResizeEnabled == other.animationWindowsResizeEnabled
          && animationWindowsResizeDurationMs == other.animationWindowsResizeDurationMs
          && animationWindowsResizeCurve == other.animationWindowsResizeCurve
          && animationWindowsOpacityEnabled == other.animationWindowsOpacityEnabled
          && animationWindowsOpacityDurationMs == other.animationWindowsOpacityDurationMs
          && animationWindowsOpacityCurve == other.animationWindowsOpacityCurve
          && animationBorderEnabled == other.animationBorderEnabled
          && animationBorderDurationMs == other.animationBorderDurationMs
          && animationBorderCurve == other.animationBorderCurve
          && animationDimUnfocusedEnabled == other.animationDimUnfocusedEnabled
          && animationDimUnfocusedDurationMs == other.animationDimUnfocusedDurationMs
          && animationDimUnfocusedCurve == other.animationDimUnfocusedCurve
          && animationDimUnfocusedDim == other.animationDimUnfocusedDim
          && animationWindowsInEffect == other.animationWindowsInEffect
          && animationWindowsOutEffect == other.animationWindowsOutEffect
          && animationWindowsMoveEffect == other.animationWindowsMoveEffect
          && animationBorderEffect == other.animationBorderEffect
          && animationDimUnfocusedEffect == other.animationDimUnfocusedEffect;
    }
  };

  // Resolved result: merge of all matching rules (last writer wins per field).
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
    std::optional<bool> defaultPinned;
    std::optional<bool> focusOnActivate;
    std::optional<bool> windowedFullscreen;
    std::optional<bool> attachToParent;
    std::optional<bool> confinePointer;
    std::optional<double> touchpadScrollFactor;
    std::optional<bool> allowShortcutsInhibit;
    std::optional<bool> backgroundRender;
    std::optional<bool> blockCapture;
    std::optional<bool> blockMove;
    std::optional<VrrMode> vrr;
    std::optional<bool> allowTearing;
    std::optional<HdrMode> hdr;
    std::optional<double> dimBehind;
    std::optional<double> opacity;
    std::optional<bool> blur;
    std::optional<bool> blurPopups;
    std::optional<bool> blurClientRequests;
    std::optional<double> blurIgnoreAlpha;
    std::optional<bool> blurOptimized;
    std::optional<TitleBarMode> titleBar;
    std::optional<std::vector<TitleBarButton>> titleBarButtons;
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
    std::optional<std::array<float, 4>> borderColorFocused;
    std::optional<std::array<float, 4>> borderColorUnfocused;
    std::optional<std::array<float, 4>> borderColorOuter;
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
    std::optional<int> borderWidth;
    std::optional<int> outerBorderWidth;
    std::optional<int> cornerRadius;
    std::optional<bool> shadow;
    std::optional<std::string> borderEffect;
    std::optional<bool> borderUnfocused;
    std::optional<std::string> windowEffect;
    std::optional<std::string> backdropEffect;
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
    std::optional<std::string> animationWindowsInEffect;
    std::optional<std::string> animationWindowsOutEffect;
    std::optional<std::string> animationWindowsMoveEffect;
    std::optional<std::string> animationBorderEffect;
    std::optional<std::string> animationDimUnfocusedEffect;
    bool operator==(const ResolvedWindowRule&) const = default;
  };

  // The layer-shell layers a `[[layer_rule]]` can select with `match.layer`.
  enum class LayerShellLayer {
    Background,
    Bottom,
    Top,
    Overlay,
  };

  struct LayerRule {
    std::optional<std::string> backdropEffect;
    std::optional<int> cornerRadius;
    RegexPatterns namespacePatterns;
    std::optional<LayerShellLayer> matchLayer;
    std::optional<bool> matchAtStartup;
    std::optional<bool> blur;
    std::optional<bool> blurPopups;
    std::optional<double> dimBehind;
    std::optional<double> ignoreAlpha;
    std::optional<bool> optimized;
    std::optional<bool> blockCapture;

    // See WindowRule: the regexes are derived from the patterns.
    bool operator==(const LayerRule& other) const {
      return namespacePatterns == other.namespacePatterns
          && backdropEffect == other.backdropEffect
          && cornerRadius == other.cornerRadius
          && matchLayer == other.matchLayer
          && matchAtStartup == other.matchAtStartup
          && blur == other.blur
          && blurPopups == other.blurPopups
          && dimBehind == other.dimBehind
          && ignoreAlpha == other.ignoreAlpha
          && optimized == other.optimized
          && blockCapture == other.blockCapture;
    }
  };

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

  // Grants extra globals to security-context clients whose metadata matches.
  // Additive only: the base allowed set cannot be narrowed from configuration.
  struct SecurityContextRule {
    RegexPatterns sandboxEnginePatterns;
    RegexPatterns appIdPatterns;
    std::vector<std::string> allowGlobals;

    // See WindowRule: the regexes are derived from the patterns.
    bool operator==(const SecurityContextRule& other) const {
      return sandboxEnginePatterns == other.sandboxEnginePatterns
          && appIdPatterns == other.appIdPatterns
          && allowGlobals == other.allowGlobals;
    }
  };

  struct Config {
    // Every color Umbriel draws, each an independent literal. `background`
    // through `error` are the palette Umbriel's own panels paint with: the
    // cheatsheet, the diagnostics banner, the quit confirmation, and overview
    // badge text.
    struct Colors {
      struct TitleBar {
        std::array<float, 4> background{0.1607843F, 0.1607843F, 0.2F, 1.0F};
        std::array<float, 4> backgroundUnfocused{0.1019608F, 0.1019608F, 0.1215686F, 1.0F};
        std::array<float, 4> text{0.9098039F, 0.9098039F, 0.9176471F, 1.0F};
        std::array<float, 4> textUnfocused{0.5411765F, 0.5411765F, 0.5725490F, 1.0F};
        std::array<float, 4> close{1.0F, 0.4196078F, 0.4196078F, 1.0F};
        std::array<float, 4> closeGlyph{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
        std::array<float, 4> closeGlyphHover{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
        std::array<float, 4> maximize{0.4784314F, 0.6392157F, 1.0F, 1.0F};
        std::array<float, 4> maximizeGlyph{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
        std::array<float, 4> maximizeGlyphHover{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
        std::array<float, 4> minimize{1.0F, 0.8196078F, 0.4F, 1.0F};
        std::array<float, 4> minimizeGlyph{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
        std::array<float, 4> minimizeGlyphHover{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
        bool operator==(const TitleBar&) const = default;
      } titleBar;
      std::array<float, 4> background{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
      std::array<float, 4> textPrimary{0.9098039F, 0.9098039F, 0.9176471F, 1.0F};
      std::array<float, 4> textMuted{0.5411765F, 0.5411765F, 0.5725490F, 1.0F};
      std::array<float, 4> accentPrimary{0.4784314F, 0.6392157F, 1.0F, 1.0F};
      std::array<float, 4> accentSecondary{0.9607843F, 0.7882353F, 0.4196078F, 1.0F};
      std::array<float, 4> warning{0.9607843F, 0.7882353F, 0.4196078F, 1.0F};
      std::array<float, 4> error{1.0F, 0.4196078F, 0.4196078F, 1.0F};
      // Drop-target preview during a drag.
      std::array<float, 4> insertHint{0.4980392F, 0.7843137F, 1.0F, 0.5019608F};
      // Fullscreen gaps and the lock screen.
      std::array<float, 4> backdrop{0.0F, 0.0F, 0.0F, 1.0F};
      std::array<float, 4> shadow{0.0F, 0.0F, 0.0F, 0.4980392F};

      struct Border {
        std::array<float, 4> focused{0.4784314F, 0.6392157F, 1.0F, 1.0F};
        std::array<float, 4> unfocused{0.1607843F, 0.1607843F, 0.2F, 1.0F};
        // No focus variant.
        std::array<float, 4> outer{0.1019608F, 0.1019608F, 0.1215686F, 1.0F};
        bool operator==(const Border&) const = default;
      } border;

      struct Overview {
        // Composited over the desktop background while the overview is visible.
        std::array<float, 4> backgroundTint{0.0627451F, 0.0627451F, 0.0784314F, 0.1882353F};
        // Rounded background behind each workspace; alpha controls opacity.
        std::array<float, 4> workspaceBackground{0.0F, 0.0F, 0.0F, 0.2666667F};
        std::array<float, 4> badge{0.4784314F, 0.6392157F, 1.0F, 1.0F};
        // Shadow color for workspace previews and spread thumbnails; when omitted, follows colors.shadow.
        std::optional<std::array<float, 4>> shadow;
        bool operator==(const Overview&) const = default;
      } overview;

      struct TabBar {
        // Every tab that is neither shown nor urgent.
        std::array<float, 4> background{0.1019608F, 0.1019608F, 0.1215686F, 1.0F};
        std::array<float, 4> text{0.5411765F, 0.5411765F, 0.5725490F, 1.0F};
        // The shown tab of the focused column.
        std::array<float, 4> active{0.4784314F, 0.6392157F, 1.0F, 1.0F};
        std::array<float, 4> activeText{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
        // The shown tab of any other column.
        std::array<float, 4> activeUnfocused{0.1607843F, 0.1607843F, 0.2F, 1.0F};
        std::array<float, 4> activeUnfocusedText{0.9098039F, 0.9098039F, 0.9176471F, 1.0F};
        // A hidden tab whose window asks for attention.
        std::array<float, 4> urgent{1.0F, 0.4196078F, 0.4196078F, 1.0F};
        std::array<float, 4> urgentText{0.0784314F, 0.0784314F, 0.0980392F, 1.0F};
        // Between the slots of a joined or framed bar.
        std::array<float, 4> tabGap{0.0509804F, 0.0509804F, 0.0627451F, 1.0F};
        bool operator==(const TabBar&) const = default;
      } tabBar;

      bool operator==(const Colors&) const = default;
    } colors;

    struct Appearance {
      struct TitleBar {
        TitleBarMode mode = TitleBarMode::Off;
        int height = 28;
        std::string font = "sans 10";
        TitleAlign titleAlign = TitleAlign::Left;
        TitleBarButtonSide buttonPosition = TitleBarButtonSide::Right;
        int buttonCornerRadius = -1;
        int buttonSize = -1;
        int buttonGap = 8;
        int buttonPadding = -1;
        TitleBarButtonGlyph buttonGlyph = TitleBarButtonGlyph::Hover;
        // Symbol side and stroke width in logical pixels; -1 derives each from the button size.
        int buttonGlyphSize = -1;
        double buttonGlyphStroke = -1.0;
        bool buttonBackground = true;
        // Read from the title outward: the last one sits at the bar's edge.
        std::vector<TitleBarButton> buttons{TitleBarButton::Minimize, TitleBarButton::Maximize, TitleBarButton::Close};
        struct Actions {
          std::optional<Keybind> doubleClick = [] {
            Keybind bind;
            bind.action = KeybindAction::ToggleMaximize;
            return bind;
          }();
          std::optional<Keybind> middleClick;
          std::optional<Keybind> rightClick;
          std::optional<Keybind> scrollUp;
          std::optional<Keybind> scrollDown;
          bool operator==(const Actions&) const = default;
        } actions;
        TitleBarButtonGeometry buttonGeometry() const {
          return {.size = buttonSize, .gap = buttonGap, .padding = buttonPadding};
        }
        bool operator==(const TitleBar&) const = default;
      } titleBar;
      int borderWidth = 2;
      int outerBorderWidth = 0;
      int cornerRadius = 12;
      CornerShape cornerShape = CornerShape::Smooth;
      double dragOpacity = 0.75;
      // Fullscreen windows ignore window rule opacity and draw over the backdrop. When false, a fullscreen window with
      // rule or client transparency shows the desktop instead.
      bool opaqueFullscreen = true;
      struct Blur {
        bool enabled = true;
        // Default for honoring client-requested backdrop blur; window rules may override it.
        bool clientRequests = true;
        bool optimized = true;
        // Share one live blur operation across the title bar and client.
        bool includeTitleBar = false;
        int passes = 2;
        int radius = 5;
        double noise = 0.02;
        double brightness = 0.9;
        double contrast = 0.9;
        double saturation = 1.1;
        bool operator==(const Blur&) const = default;
      } blur;
      struct Shadow {
        bool enabled = true;
        int softness = 10;
        int offsetX = 2;
        int offsetY = 2;
        bool operator==(const Shadow&) const = default;
      } shadow;
      // The strip a tabbed column draws across one edge.
      struct TabBar {
        TabBarPosition position = TabBarPosition::Top;
        TabBarAttach attach = TabBarAttach::None;
        // Thickness: the bar's height on the top or bottom edge, its width on the left or right.
        int height = 24;
        // A Pango font description.
        std::string font = "sans 10";
        // Space a title keeps from either end of its slot.
        int padding = 8;
        // Space between neighbouring slots.
        int tabGap = 2;
        // Space between the bar and its window when it is not attached; -1 follows the layout gap.
        int gap = -1;
        // -1 follows corner_radius.
        int cornerRadius = -1;
        // {title}, {app_id} and {index} are replaced; a window without a title shows its app id instead. Empty
        // draws the slots alone.
        std::string titleFormat = "{title}";
        TitleAlign titleAlign = TitleAlign::Center;
        // A tabbed column of one window draws no bar and gives up its space.
        bool hideWhenSingle = false;
        // False draws no bar for any tab group the user has not shown one for; the tabs keep working, and take its
        // space.
        bool visible = true;
        // Slots the bar shows at once; 0 shows every tab.
        int maxTabs = 0;
        TabOverflow overflow = TabOverflow::Scroll;
        bool operator==(const TabBar&) const = default;
      } tabBar;
      bool preferNoCsd = true;

      int totalBorderWidth() const { return borderWidth + outerBorderWidth; }
      bool operator==(const Appearance&) const = default;
    } appearance;

    struct Animation {
      bool enabled = true;
      int durationMs = 250;
      AnimationCurve curve{.easing = Easing::EaseOutCubic};
      std::map<std::string, BezierCurve> beziers;
      std::map<std::string, SpringConfig> springs;
      struct WindowsIn {
        std::string effect;
        bool enabled = true;
        // Springs derive their own length; duration_ms stays at the shared value for a duration-based curve.
        int durationMs = 250;
        AnimationCurve curve{.easing = Easing::Spring, .spring = {.damping = 1.0, .stiffness = 900.0}};
        WindowAnimationStyle style = WindowAnimationStyle::Popin;
        double scale = 0.5;
        // "slide" moves per-buffer instead of fading through the built-in shader.
        bool isSlide() const { return style == WindowAnimationStyle::Slide; }
        bool operator==(const WindowsIn&) const = default;
      } windowsIn;

      struct WindowsOut {
        std::string effect;
        bool enabled = true;
        int durationMs = 250;
        AnimationCurve curve{.easing = Easing::Spring, .spring = {.damping = 1.0, .stiffness = 1400.0}};
        WindowAnimationStyle style = WindowAnimationStyle::Popin;
        double scale = 0.8;
        bool isSlide() const { return style == WindowAnimationStyle::Slide; }
        bool operator==(const WindowsOut&) const = default;
      } windowsOut;

      struct WindowsMove {
        std::string effect;
        bool enabled = true;
        int durationMs = 250;
        AnimationCurve curve{.easing = Easing::Spring, .spring = {.damping = 1.0, .stiffness = 800.0}};
        bool operator==(const WindowsMove&) const = default;
      } windowsMove;

      // The size half of a tiled window's layout change; windows_move keeps the position.
      struct WindowsResize {
        bool enabled = true;
        int durationMs = 250;
        AnimationCurve curve{.easing = Easing::Spring, .spring = {.damping = 1.0, .stiffness = 900.0}};
        // Deform a floating window like an elastic sheet during pointer resizes.
        bool physics = false;
        bool operator==(const WindowsResize&) const = default;
      } windowsResize;

      struct Workspaces {
        WorkspaceAnimationStyle style = WorkspaceAnimationStyle::Slide;
        std::string effect;
        bool enabled = true;
        int durationMs = 250;
        AnimationCurve curve{.easing = Easing::Spring, .spring = {.damping = 1.0, .stiffness = 800.0}};
        bool operator==(const Workspaces&) const = default;
      } workspaces;

      struct Overview {
        std::string effect;
        bool enabled = true;
        int durationMs = 250;
        AnimationCurve curve{.easing = Easing::Spring, .spring = {.damping = 1.0, .stiffness = 800.0}};
        // Filmstrip movement between workspace previews, for the wheel, the keyboard and touchpad releases alike. A
        // spring curve settles from the current position and carries the release velocity of a gesture; any other
        // curve runs over duration_ms and ignores it.
        AnimationCurve workspaceCurve{.easing = Easing::Spring, .spring = {.damping = 1.0, .stiffness = 1000.0}};
        bool operator==(const Overview&) const = default;
      } overview;

      struct Scratchpad {
        std::string effect;
        bool enabled = true;
        int durationMs = 250;
        AnimationCurve curve{.easing = Easing::Spring, .spring = {.damping = 1.0, .stiffness = 800.0}};
        double dim = 0.8;
        bool blur = false;
        // Backdrop blur strength, 0.0-1.0.
        double blurStrength = 1.0;
        bool operator==(const Scratchpad&) const = default;
      } scratchpad;

      // Taper into the target supplied by the shell. Otherwise scale toward the bottom center of the usable area.
      struct WindowsMinimize {
        bool enabled = true;
        int durationMs = 300;
        AnimationCurve curve{.easing = Easing::EaseInOutSine};
        double scale = 0.5;
        bool operator==(const WindowsMinimize&) const = default;
      } windowsMinimize;

      // The shade over a window while a modal dialog is attached to it. `dim` stays without the fade when disabled.
      struct Dialogs {
        bool enabled = true;
        int durationMs = 250;
        AnimationCurve curve{.easing = Easing::EaseOutCubic};
        double dim = 0.3;
        bool operator==(const Dialogs&) const = default;
      } dialogs;

      struct Border {
        std::string effect;
        bool enabled = true;
        int durationMs = 250;
        AnimationCurve curve{.easing = Easing::Spring, .spring = {.damping = 1.0, .stiffness = 900.0}};
        bool operator==(const Border&) const = default;
      } border;

      struct WindowsOpacity {
        bool enabled = true;
        int durationMs = 250;
        AnimationCurve curve{.easing = Easing::Spring, .spring = {.damping = 1.0, .stiffness = 900.0}};
        bool operator==(const WindowsOpacity&) const = default;
      } windowsOpacity;

      // The black shade over unfocused windows. With `enabled = false` or animation off it applies unfaded.
      struct DimUnfocused {
        std::string effect;
        bool enabled = true;
        int durationMs = 250;
        AnimationCurve curve{.easing = Easing::EaseOutCubic};
        double dim = 0.0;
        bool operator==(const DimUnfocused&) const = default;
      } dimUnfocused;

      struct Layers {
        std::string effect;
        bool enabled = false;
        int durationMs = 250;
        AnimationCurve curve{.easing = Easing::EaseOutCubic};
        bool operator==(const Layers&) const = default;
      } layers;

      struct WindowsDrag {
        // Deform the window like an elastic sheet while it is dragged by the pointer.
        bool physics = false;
        // Spring sheet tuning (see view/drag_physics.h); the defaults are the
        // values the simulation shipped with.
        double stiffness = 36.0;
        double damping = 6.5;
        double coupling = 100.0;
        double pointerResponse = 2.0;
        double maxDisplacementPx = 200.0;
        double settleAfterPauseS = 0.25;
        bool operator==(const WindowsDrag&) const = default;
      } windowsDrag;

      // The preset an event names through `effect =` and whether the event is enabled. `effect` is null for slots
      // without a config event.
      struct EventEffect {
        const std::string* effect = nullptr;
        bool enabled = false;
      };
      EventEffect eventEffect(AnimationEvent event) const {
        switch (event) {
        case AnimationEvent::WindowsIn:
          return {&windowsIn.effect, windowsIn.enabled};
        case AnimationEvent::WindowsOut:
          return {&windowsOut.effect, windowsOut.enabled};
        case AnimationEvent::WindowsMove:
          return {&windowsMove.effect, windowsMove.enabled};
        case AnimationEvent::Workspaces:
          return {&workspaces.effect, workspaces.enabled};
        case AnimationEvent::Overview:
          return {&overview.effect, overview.enabled};
        case AnimationEvent::Scratchpad:
          return {&scratchpad.effect, scratchpad.enabled};
        case AnimationEvent::Border:
          return {&border.effect, border.enabled};
        case AnimationEvent::DimUnfocused:
          return {&dimUnfocused.effect, dimUnfocused.enabled};
        case AnimationEvent::Layers:
          return {&layers.effect, layers.enabled};
        case AnimationEvent::Window:
        case AnimationEvent::Overlay:
        case AnimationEvent::BorderEffect:
        case AnimationEvent::WindowsResize:
        case AnimationEvent::Drag:
          return {};
        }
        return {};
      }

      bool operator==(const Animation&) const = default;
    } animation;
    Effects effects;

    struct Overview {
      // Workspace scale when fully zoomed out.
      double zoom = 0.5;
      // Touchpad travel and wheel accumulation in the overview, by the physical direction of the movement rather
      // than the output's workspace axis. Independent of an input device's own scroll_factor.
      double scrollFactorHorizontal = 1.0;
      double scrollFactorVertical = 1.0;
      // Blur the wallpaper behind the filmstrip while the overview is visible. Uses [appearance.blur] parameters;
      // inert when appearance blur is disabled.
      bool backgroundBlur = true;
      // Mirror the output's background- and bottom-layer surfaces inside every workspace preview instead of the flat
      // colors.overview.workspace_background fill. The real bottom layer is hidden while the overview is open, so a
      // surface there appears once per workspace rather than twice at two scales.
      bool workspaceWallpaper = true;
      // Keyboard shortcut badges on overview cards. Pressing a badge key focuses
      // that window and closes the overview.
      bool shortcuts = true;
      // Window title on every overview card.
      bool titles = true;
      // Close button on every overview card.
      bool closeButtons = true;
      // Favorite badge keys in preference order, one ASCII character each.
      std::string shortcutKeys = "1234567890";
      // Enable right-button drag navigation in the overview.
      bool rightButtonPan = false;
      struct Spread {
        bool allWorkspaces = true;
        bool allOutputs = true;
        // Live miniatures of the output's workspaces along its workspace-axis edge: click to switch, drop a card to
        // move its window.
        bool workspaceStrip = true;
        // Scale on the built-in miniature size.
        double stripSize = 1.0;
        bool showAppIcon = false;
        bool operator==(const Spread&) const = default;
      } spread;
      struct Switcher {
        SwitcherStyle style = SwitcherStyle::Carousel;
        bool mru = false;
        bool showCaption = true;
        bool showCount = true;
        bool showAppIcon = true;
        bool colorizeIcons = false;
        bool showAllOutputs = true;
        bool currentWorkspaceOnly = false;
        bool operator==(const Switcher&) const = default;
      } switcher;
      bool operator==(const Overview&) const = default;
    } overview;

    struct HotCorner {
      bool enabled = false;
      int delayMs = 500;
      std::optional<Keybind> action;
      bool operator==(const HotCorner&) const = default;
    };

    struct HotCorners {
      // Corners are ordered top-left, top-right, bottom-left, bottom-right.
      std::array<HotCorner, 4> corners;
      bool operator==(const HotCorners&) const = default;
    } hotCorners;

    struct HotEdge {
      bool enabled = false;
      int resistancePx = 300;
      std::optional<Keybind> action;
      bool overview = false;
      bool operator==(const HotEdge&) const = default;
    };

    struct HotEdges {
      // Edges are ordered left, right, top, bottom, matching OutputDirection.
      std::array<HotEdge, 4> edges;
      bool operator==(const HotEdges&) const = default;
    } hotEdges;

    struct Layout {
      LayoutMode mode = LayoutMode::Scrolling;
      int gap = 8;
      LayoutStruts struts;
      std::vector<double> extentPresets{1.0 / 3, 0.5, 2.0 / 3};
      FullscreenExitScope newExitsFullscreen = FullscreenExitScope::None;
      ClientMaximize clientMaximize = ClientMaximize::Column;
      NewFloatingPlacement newFloatingPlacement = NewFloatingPlacement::Center;
      struct Scrolling {
        std::optional<double> defaultExtentFraction;
        bool centerUnderfullStrip = true;
        std::optional<UnderfullStripAlign> underfullStripAlign;
        CenterFocusedColumn centerFocused = CenterFocusedColumn::Never;
        // Center the column picked in the overview on close, like column-center, whatever centerFocused says.
        bool centerOnOverviewSelect = false;
        // Logical pixels per layout-scroll action.
        int scrollStep = 60;
        // A tile's title bar dragged along the strip pans it instead of moving the window.
        bool titleBarPan = false;
        bool operator==(const Scrolling&) const = default;
      } scrolling;
      struct Dwindle {
        bool preserveSplit = false;
        bool newTowardCursor = false;
        bool operator==(const Dwindle&) const = default;
      } dwindle;
      struct Master {
        double defaultWidthFraction = 0.55;
        bool newOnTop = true;
        bool newBecomesMaster = false;
        MasterPosition position = MasterPosition::Left;
        bool operator==(const Master&) const = default;
      } master;
      struct Stacking {
        bool dropZones = true;
        // What each drop zone does with the window it catches.
        DropZoneActions dropZoneActions;
        bool operator==(const Stacking&) const = default;
      } stacking;
      struct Tabs {
        ColumnDisplay defaultDisplay = ColumnDisplay::Normal;
        NewTabPosition newTabPosition = NewTabPosition::End;
        bool wrapFocus = true;
        bool scrollSwitchesTabs = true;
        bool middleClickCloses = false;
        bool operator==(const Tabs&) const = default;
      } tabs;
      bool operator==(const Layout&) const = default;
    } layout;

    // Clear `layout.gap` outside decoration edges: borders are drawn outside the
    // surface, so tile spacing and usable-area insets include total border width.
    int layoutGap() const { return layout.gap + 2 * appearance.totalBorderWidth(); }
    int layoutEdgePad() const { return layout.gap + appearance.totalBorderWidth(); }

    struct Workspaces {
      // Re-selecting the active workspace jumps back to the previous one.
      bool backAndForth = false;
      bool emptyAbove = false;
      CrossOutputSwitch crossOutputSwitch = CrossOutputSwitch::Focus;
      // Skip unoccupied workspaces when switching to the next or previous workspace.
      bool skipEmpty = false;
      bool operator==(const Workspaces&) const = default;
    } workspaces;

    struct Screenshot {
      bool freezeScreen = true;
      bool confirmRegion = true;
      RegionModifier regionModifier = RegionModifier::None;
      float regionBorderWidth = 2.0F;
      float regionDimOpacity = 0.52F;
      bool showRegionHint = true;
      bool showRegionDimensions = true;
      std::string path = "~/Pictures/Screenshots/%Y-%m-%d_%H-%M-%S.png";
      bool copyToClipboard = true;
      bool saveToFile = true;
      bool operator==(const Screenshot&) const = default;
    } screenshot;

    struct ScreenCast {
      // Allow target-changing actions immediately. By default, the first such
      // action during a share requires explicit confirmation.
      bool disableDynamicConfirmation = false;
      bool operator==(const ScreenCast&) const = default;
    } screenCast;

    struct General {
      std::vector<std::string> autostart;
      // Symbolic `Mod` in keybinds. Unset preserves the runtime default:
      // Super on DRM, Alt when running nested.
      std::optional<ModifierKey> modKey;
      uint32_t modMask() const;
      // Start wlroots' Xwayland server (lazily) for X11 app support. Requires restart.
      bool xwayland = true;
      // Present outputs to X11 clients at their physical resolution, so they render at native size instead of being
      // upscaled on scaled outputs. Requires restart.
      bool xwaylandNativeResolution = false;
      // Run an XSETTINGS manager in Xwayland that announces the X screen scale and cursor theme. Requires restart.
      bool xwaylandXsettings = true;
      // Connector or monitor identity to publish as the X11 primary. Empty leaves RandR unmanaged.
      std::string xwaylandPrimaryOutput;
      // Wait for composed NVIDIA output frames when no explicit synchronization timeline is available.
      bool nvidiaSyncWorkaround = true;
      // Show the keybinds cheatsheet overlay on startup.
      bool showCheatsheet = true;
      // Honor activation requests by focusing and revealing the target window.
      bool focusOnActivate = false;
      // Hang a modal dialog on its parent's frame, so it follows the parent and holds its input.
      bool attachModalDialogs = true;
      // Honor maximized state restored by a client while its window opens.
      bool honorRestoredMaximize = false;
      bool operator==(const General&) const = default;
    } general;

    struct Drm {
      // Absolute card or render-node paths. Either node excludes the whole GPU.
      std::vector<std::string> ignoredDevices;
      // Canonical PCI domain:bus:slot.function addresses.
      std::vector<std::string> ignoredPciAddresses;

      bool configured() const { return !ignoredDevices.empty() || !ignoredPciAddresses.empty(); }
      bool operator==(const Drm&) const = default;
    } drm;

    struct Environment {
      // Ordered NAME=value pairs exported to the compositor and the native session's systemd user manager.
      std::vector<std::pair<std::string, std::string>> variables;
      bool operator==(const Environment&) const = default;
    } environment;

    struct Events {
      std::string lidClose;
      std::string lidOpen;
      bool operator==(const Events&) const = default;
    } events;

    struct Input {
      // Advertise and accept the primary-selection clipboard used for
      // middle-click paste.
      bool middleClickPaste = true;
      // Let a client start an interactive move from its own drag area
      // (xdg_toplevel.move), such as a CSD title bar or Chromium tab strip.
      bool clientWindowDrag = true;
      // Let any X11 application emulate desktop input through XTest without
      // a permission prompt. X11 names are self-reported, so this trusts every
      // X11 client.
      bool x11InputAllow = false;
      // Retarget an interactive window drag with the free mouse button: float
      // it, pin it, or leave the drag alone.
      WindowDragToggle windowDragToggle = WindowDragToggle::None;
      // What a second Mod+right-click on the same window within the
      // double-click window does. "none" keeps Mod+right-click a pure resize
      // drag.
      ModRightDoubleClick modRightDoubleClick = ModRightDoubleClick::None;
      // Resize tiled windows by dragging their edges, the border and the gap beside it, without the modifier.
      bool tiledEdgeResize = false;

      struct Keyboard {
        // Comma-separated XKB layout list ("us,de"); the first entry is active at startup. `options` carries XKB option
        // names such as `grp:alt_shift_toggle`, which is what makes a second layout reachable from the keyboard itself
        // rather than only through the `keyboard-layout-next` action.
        std::string layout;
        std::string variant;
        std::string options;
        std::string model;
        int repeatRate = 25;
        int repeatDelay = 600;
        bool numlockToggle = false;
        // Global by default: the layout is one session-wide setting, which is the
        // behaviour every existing config already relies on.
        TrackLayout trackLayout = TrackLayout::Global;
        bool operator==(const Keyboard&) const = default;
      } keyboard;

      struct Touchpad {
        bool enabled = true;
        std::optional<bool> tap = true;
        std::optional<bool> tapAndDrag;
        std::optional<DragLock> dragLock;
        std::optional<bool> naturalScroll;
        std::optional<bool> leftHanded;
        std::optional<AccelProfile> accelProfile;
        std::optional<double> sensitivity;
        // Touchpad scroll speed multiplier. `scroll_factor` is either one number
        // for both axes or a table with per-axis `horizontal`/`vertical` overrides.
        // A missing axis, or the whole key absent, stays at identity 1.0. Only the
        // continuous two-finger delta is scaled, never the discrete notches.
        struct ScrollFactor {
          std::optional<double> horizontal = std::nullopt;
          std::optional<double> vertical = std::nullopt;
          bool operator==(const ScrollFactor&) const = default;
        };
        std::optional<ScrollFactor> scrollFactor;
        std::optional<bool> disableWhileTyping;
        std::optional<bool> disableOnExternalMouse;
        std::optional<ScrollMethod> scrollMethod;
        std::optional<ClickMethod> clickMethod;
        std::optional<TapButtonMap> tapButtonMap;
        // Physical finger directions of a 3- or 4-finger swipe, independent of natural scrolling.
        struct SwipeDirections {
          SwipeAction up = SwipeAction::Workspaces;
          SwipeAction down = SwipeAction::Workspaces;
          SwipeAction left = SwipeAction::Workspaces;
          SwipeAction right = SwipeAction::Workspaces;
          bool operator==(const SwipeDirections&) const = default;
        };
        struct Gestures {
          SwipeDirections threeFinger;
          SwipeDirections fourFinger{
              .up = SwipeAction::Overview,
              .down = SwipeAction::OverviewSpread,
              .left = SwipeAction::None,
              .right = SwipeAction::None,
          };
          bool operator==(const Gestures&) const = default;
        } gestures;
        bool operator==(const Touchpad&) const = default;
      } touchpad;

      struct Mouse {
        std::optional<bool> naturalScroll;
        std::optional<bool> leftHanded;
        std::optional<AccelProfile> accelProfile;
        // Evdev BTN_* code libinput turns into a scroll modifier: holding it makes pointer motion scroll instead of
        // clicking. Unset leaves the device's libinput default alone.
        std::optional<uint32_t> scrollButton;
        // One press latches scrolling on, the next releases it, instead of requiring a hold.
        std::optional<bool> scrollButtonLock;
        double sensitivity = 0.0;
        // Wheel scroll multiplier for applications, same shape as the touchpad's; scales both the delta and the
        // value120 notches, since most clients size a wheel step from the notches alone.
        std::optional<Touchpad::ScrollFactor> scrollFactor;
        bool operator==(const Mouse&) const = default;
      } mouse;

      struct Cursor {
        std::string theme;
        int size = 24;
        bool hardwareCursor = true;
        // Warp to the window selected by explicit focus-navigation actions.
        bool followsFocus = false;
        // Warp to a newly mapped window that receives initial focus.
        bool warpOnOpen = false;
        bool hideWhenTyping = false;
        // Milliseconds without pointer activity before hiding the cursor. Zero disables it.
        int hideTimeoutMs = 0;
        // Hide the cursor while the touchscreen is used; pointer activity restores it.
        bool hideOnTouch = true;
        bool operator==(const Cursor&) const = default;
      } cursor;

      // Auto-scroll a scrolling layout while a data drag sits near one of its ends.
      struct DragEdgeScroll {
        bool enabled = true;
        int triggerZone = 30;
        int delayMs = 100;
        double maxSpeed = 1500.0;
        bool operator==(const DragEdgeScroll&) const = default;
      } dragEdgeScroll;

      struct Focus {
        FollowsMouse followsMouse = FollowsMouse::Off;
        bool followsMouseEnabled() const { return followsMouse != FollowsMouse::Off; }
        std::optional<double> followsMouseMaxScroll;
        // false narrows hover to focus alone: raising is left to clicks, keybinds, and activation, so sweeping the
        // pointer across a larger window underneath cannot bury the window above it.
        bool hoverRaises = true;
        int hoverRaiseDelayMs = 0;
        // false narrows refocus to focus alone: anything considered a refocus (workspace/output switch, layer unfocus,
        // or higher up window close) does not raise the window.
        bool refocusRaises = true;
        bool operator==(const Focus&) const = default;
      } focus;

      struct Tablet {
        // false silences the tablet and its pads via libinput
        bool enabled = true;
        // empty = no static output mapping
        std::string mapToOutput;
        bool mapToFocusedOutput = false;
        bool mapToFocusedWindow = false;
        bool leftHanded = false;
        std::optional<std::array<float, 6>> calibrationMatrix;
        bool operator==(const Tablet&) const = default;
      } tablet;

      struct Touch {
        bool enabled = true;
        // empty = no static output mapping
        std::string mapToOutput;
        bool operator==(const Touch&) const = default;
      } touch;

      struct Device {
        std::string name;
        std::optional<std::string> layout;
        std::optional<std::string> variant;
        std::optional<std::string> options;
        std::optional<std::string> model;
        std::optional<int> repeatRate;
        std::optional<int> repeatDelay;
        std::optional<bool> enabled;
        std::optional<bool> tap;
        std::optional<bool> tapAndDrag;
        std::optional<DragLock> dragLock;
        std::optional<bool> naturalScroll;
        std::optional<bool> leftHanded;
        std::optional<AccelProfile> accelProfile;
        std::optional<double> sensitivity;
        std::optional<bool> disableWhileTyping;
        std::optional<ScrollMethod> scrollMethod;
        std::optional<ClickMethod> clickMethod;
        std::optional<TapButtonMap> tapButtonMap;
        std::optional<uint32_t> scrollButton;
        std::optional<bool> scrollButtonLock;
        bool operator==(const Device&) const = default;
      };

      std::vector<Device> devices;
      const Device* findDevice(std::string_view name) const;
      bool operator==(const Input&) const = default;
    } input;

    std::vector<Keybind> keybinds;
    std::map<std::string, std::map<std::string, std::string>> globalShortcuts;
    std::vector<OutputRule> outputs;
    std::vector<WindowRule> windowRules;
    std::vector<LayerRule> layerRules;
    std::vector<SecurityContextRule> securityContextRules;
    std::vector<ScratchpadConfig> scratchpads;   // [[scratchpad]] definitions
    std::vector<WorkspaceConfig> workspaceRules; // [[workspace]] declarations and layout rules

    // Capabilities are manager-wide, so a window rule may require blur even when the default is off.
    bool clientBlurAvailable() const {
      return appearance.blur.enabled
          && (appearance.blur.clientRequests || std::ranges::any_of(windowRules, [](const WindowRule& rule) {
                return rule.blurClientRequests.value_or(false);
              }));
    }

    // True when any surface may sample the cached background blur, so every
    // output has to keep its optimized blur node alive.
    bool optimizedBlurNeeded() const {
      if (appearance.blur.optimized) {
        return true;
      }
      for (const WindowRule& rule : windowRules) {
        if (rule.blurOptimized.value_or(false)) {
          return true;
        }
      }
      return std::ranges::any_of(layerRules, [](const LayerRule& rule) { return rule.optimized.value_or(false); });
    }

    bool operator==(const Config&) const = default;
  };

  // Palette order shaders see through umbriel_palette_at: accent_primary, accent_secondary, warning, error.
  inline std::array<std::array<float, 4>, 4> effectPalette(const Config::Colors& colors) {
    return {colors.accentPrimary, colors.accentSecondary, colors.warning, colors.error};
  }

  const Config& config();
  // Write each load's diagnostics to the log. The compositor switches this on before loading; the CLI leaves it off
  // and prints from `configDiagnostics()`, and a refused override logs nothing because its load is rolled back.
  void setConfigDiagnosticLogging(bool enabled);
  void loadConfig(const char* explicitPath, const char* overridesPath = nullptr);
  ConfigReloadResult replaceConfig(const std::filesystem::path& explicitPath, std::string& errors);
  ConfigReloadResult reloadConfig();
  const std::vector<std::filesystem::path>& configWatchPaths();
  const std::vector<ConfigDiagnostic>& configDiagnostics();
  const std::filesystem::path& configRootPath();
  bool configFileMissing();
  bool configHasMissingIncludes();
} // namespace umbriel
