#pragma once

#include "config/effects.h"
#include "config/window_animation_style.h"
#include "core/easing.h"

#include <cstdint>
#include <map>
#include <string>

namespace umbriel {

  enum class WorkspaceAnimationStyle : uint8_t { Slide, Reveal };

  struct AnimationConfig {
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

    bool operator==(const AnimationConfig&) const = default;
  };

} // namespace umbriel
