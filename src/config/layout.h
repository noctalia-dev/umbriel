#pragma once

#include "config/window_region.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace umbriel {

  enum class LayoutMode {
    Scrolling,
    Dwindle,
    Master,
    Stacking,
  };

  constexpr std::string_view layoutModeName(LayoutMode mode) {
    switch (mode) {
    case LayoutMode::Scrolling:
      return "scrolling";
    case LayoutMode::Dwindle:
      return "dwindle";
    case LayoutMode::Master:
      return "master";
    case LayoutMode::Stacking:
      return "stacking";
    }
    return "scrolling";
  }

  constexpr std::optional<LayoutMode> layoutModeNamed(std::string_view name) {
    for (const LayoutMode mode :
         {LayoutMode::Scrolling, LayoutMode::Dwindle, LayoutMode::Master, LayoutMode::Stacking}) {
      if (name == layoutModeName(mode)) {
        return mode;
      }
    }
    return std::nullopt;
  }

  enum class ScrollingDirection {
    Horizontal,
    Vertical,
  };

  enum class MasterPosition {
    Left,
    Right,
    Center,
  };

  enum class CenterFocusedColumn {
    Never,
    Always,
    OnOverflow,
  };

  // Where a scrolling strip narrower than the viewport comes to rest. A side off the strip's axis falls back to
  // center; Start is internal-only for center_underfull_strip = false, which aligns to the leading edge on both axes.
  enum class UnderfullStripAlign {
    Start,
    Left,
    Right,
    Top,
    Bottom,
    Center,
  };

  struct LayoutStruts {
    int left = 0;
    int right = 0;
    int top = 0;
    int bottom = 0;
    bool operator==(const LayoutStruts&) const = default;
  };

  struct LayoutStrutOverrides {
    std::optional<int> left;
    std::optional<int> right;
    std::optional<int> top;
    std::optional<int> bottom;
    bool operator==(const LayoutStrutOverrides&) const = default;
  };

  // How a column presents its views: stacked rows that share the column, or tabs that each get the whole column while
  // only one of them shows.
  enum class ColumnDisplay : uint8_t {
    Normal,
    Tabbed,
  };

  constexpr std::string_view columnDisplayName(ColumnDisplay display) {
    return display == ColumnDisplay::Tabbed ? "tabbed" : "normal";
  }

  constexpr std::optional<ColumnDisplay> columnDisplayNamed(std::string_view name) {
    for (const ColumnDisplay display : {ColumnDisplay::Normal, ColumnDisplay::Tabbed}) {
      if (name == columnDisplayName(display)) {
        return display;
      }
    }
    return std::nullopt;
  }

  // Where a window joining a tabbed column lands among its tabs.
  enum class NewTabPosition : uint8_t {
    End,
    AfterActive,
  };

  // Which edge of a tabbed column carries its tab bar.
  enum class TabBarPosition : uint8_t {
    Top,
    Bottom,
    Left,
    Right,
  };

  // Whether a bar on that edge runs across the column, its slots side by side, rather than down it, stacked.
  constexpr bool tabBarAcross(TabBarPosition position) {
    return position == TabBarPosition::Top || position == TabBarPosition::Bottom;
  }

  // Widest a scrolling column may span, in viewports. A constant rather than unbounded so one column cannot ask a
  // client for an unreasonably huge buffer. Config and keybinds accept up to this; each layout clamps to what it
  // realizes through Layout::maxExtentFraction, so shared presets stay usable in every layout.
  constexpr double kMaxWideFraction = 4.0;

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

  inline DropZoneAction DropZoneActions::forRegion(WindowRegion region) const {
    return (*this.*kDropZoneActionMembers[static_cast<size_t>(region)]).value_or(DropZoneAction::Region);
  }

  struct DwindleConfig {
    bool preserveSplit = false;
    bool newTowardCursor = false;
    bool operator==(const DwindleConfig&) const = default;
  };

  struct MasterConfig {
    double defaultWidthFraction = 0.55;
    bool newOnTop = true;
    bool newBecomesMaster = false;
    MasterPosition position = MasterPosition::Left;
    bool operator==(const MasterConfig&) const = default;
  };

  struct StackingConfig {
    bool dropZones = true;
    // What each drop zone does with the window it catches.
    DropZoneActions dropZoneActions;
    bool operator==(const StackingConfig&) const = default;
  };

  struct LayoutConfig {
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
    DwindleConfig dwindle;
    MasterConfig master;
    StackingConfig stacking;
    struct Tabs {
      ColumnDisplay defaultDisplay = ColumnDisplay::Normal;
      NewTabPosition newTabPosition = NewTabPosition::End;
      bool wrapFocus = true;
      bool scrollSwitchesTabs = true;
      bool middleClickCloses = false;
      bool operator==(const Tabs&) const = default;
    } tabs;
    bool operator==(const LayoutConfig&) const = default;
  };

  // Per-workspace layout overrides (all optional → inherit LayoutConfig).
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
    DwindleConfig dwindle;
    MasterConfig master;
    StackingConfig stacking;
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

} // namespace umbriel
