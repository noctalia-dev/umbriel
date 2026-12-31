#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace umbriel {

  // What a dwell click does. A drag presses on one dwell and releases on the next.
  enum class DwellClickMode : uint8_t {
    Left,
    Right,
    Middle,
    Double,
    Drag,
  };

  inline constexpr std::array<std::pair<DwellClickMode, std::string_view>, 5> kDwellClickModes{{
      {DwellClickMode::Left, "left"},
      {DwellClickMode::Right, "right"},
      {DwellClickMode::Middle, "middle"},
      {DwellClickMode::Double, "double"},
      {DwellClickMode::Drag, "drag"},
  }};

  constexpr std::string_view dwellClickModeName(DwellClickMode mode) {
    return kDwellClickModes[static_cast<size_t>(mode)].second;
  }

  constexpr std::optional<DwellClickMode> dwellClickModeNamed(std::string_view name) {
    for (const auto& [mode, modeName] : kDwellClickModes) {
      if (modeName == name) {
        return mode;
      }
    }
    return std::nullopt;
  }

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

  // What a touchpad pinch drives. Zoom follows the screen magnifier; the overview values open that overview mode when
  // the fingers pinch together and close it when they spread.
  enum class PinchAction : uint8_t {
    None,
    Zoom,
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

  struct InputConfig {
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
        // Pinch is not directional; it applies to the whole finger count.
        PinchAction pinch = PinchAction::None;
        // Exponent on the pinch scale for "zoom": above 1 zooms faster, below 1 slower, and 0 holds the zoom still.
        double pinchMultiplier = 1.0;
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

    // Click by holding the pointer still.
    struct DwellClick {
      struct Indicator {
        bool enabled = true;
        std::array<float, 4> color{127.0F / 255.0F, 200.0F / 255.0F, 1.0F, 160.0F / 255.0F};
        double width = 4.0;
        // Unset follows the cursor size.
        std::optional<double> radius;
        bool operator==(const Indicator&) const = default;
      } indicator;

      bool enabled = false;
      int delayMs = 150;
      int dwellMs = 500;
      double motionThreshold = 5.0;
      DwellClickMode defaultMode = DwellClickMode::Left;
      bool modeLocked = false;
      bool operator==(const DwellClick&) const = default;
    } dwellClick;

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
    bool operator==(const InputConfig&) const = default;
  };

} // namespace umbriel
