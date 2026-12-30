#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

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

} // namespace umbriel
