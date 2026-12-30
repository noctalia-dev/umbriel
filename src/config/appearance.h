#pragma once

#include "config/keybind.h"
#include "config/layout.h"
#include "config/title_bar.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace umbriel {

  // Curve used for rounded corners across surfaces, borders, shadows, and effects.
  enum class CornerShape : uint8_t {
    Smooth,
    Circular,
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

  struct AppearanceConfig {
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
    bool operator==(const AppearanceConfig&) const = default;
  };

} // namespace umbriel
