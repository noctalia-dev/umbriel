#include "view/animation_rules.h"

#include "config/config.h"
#include "config/effects.h"
#include "config/resolve_rules.h"
#include "core/animated_value.h"
#include "scene/close_snapshots.h"

namespace umbriel {

  AnimationConfig::WindowsIn ruledWindowsIn(const ResolvedWindowRule& rules) {
    auto open = config().animation.windowsIn;
    if (rules.animationWindowsInEnabled) {
      open.enabled = *rules.animationWindowsInEnabled;
    }
    if (rules.animationWindowsInDurationMs) {
      open.durationMs = *rules.animationWindowsInDurationMs;
    }
    if (rules.animationWindowsInCurve) {
      open.curve = *rules.animationWindowsInCurve;
    }
    if (rules.animationWindowsInStyle) {
      open.style = *rules.animationWindowsInStyle;
    }
    if (rules.animationWindowsInScale) {
      open.scale = *rules.animationWindowsInScale;
    }
    return open;
  }

  std::optional<CloseSnapshotOverrides> ruledWindowsOut(const ResolvedWindowRule& rules) {
    const auto& animation = config().animation;
    const auto& close = animation.windowsOut;
    if (!animation.enabled || !rules.animationWindowsOutEnabled.value_or(close.enabled)) {
      return std::nullopt;
    }
    // Both live windows and overview cards leave a snapshot that can outlive the view and its resolved rules.
    return CloseSnapshotOverrides{
        .durationMs = rules.animationWindowsOutDurationMs.value_or(close.durationMs),
        .curve = rules.animationWindowsOutCurve.value_or(close.curve),
        .style = rules.animationWindowsOutStyle.value_or(close.style),
        .scale = rules.animationWindowsOutScale.value_or(close.scale),
        .effect = rules.animationWindowsOutEffect,
    };
  }

  AnimationConfig::WindowsMove ruledWindowsMove(const ResolvedWindowRule& rules) {
    auto move = config().animation.windowsMove;
    if (rules.animationWindowsMoveEnabled) {
      move.enabled = *rules.animationWindowsMoveEnabled;
    }
    if (rules.animationWindowsMoveDurationMs) {
      move.durationMs = *rules.animationWindowsMoveDurationMs;
    }
    if (rules.animationWindowsMoveCurve) {
      move.curve = *rules.animationWindowsMoveCurve;
    }
    return move;
  }

  AnimationConfig::WindowsResize ruledWindowsResize(const ResolvedWindowRule& rules) {
    auto resize = config().animation.windowsResize;
    if (rules.animationWindowsResizeEnabled) {
      resize.enabled = *rules.animationWindowsResizeEnabled;
    }
    if (rules.animationWindowsResizeDurationMs) {
      resize.durationMs = *rules.animationWindowsResizeDurationMs;
    }
    if (rules.animationWindowsResizeCurve) {
      resize.curve = *rules.animationWindowsResizeCurve;
    }
    return resize;
  }

  AnimationConfig::WindowsOpacity ruledWindowsOpacity(const ResolvedWindowRule& rules) {
    auto opacity = config().animation.windowsOpacity;
    if (rules.animationWindowsOpacityEnabled) {
      opacity.enabled = *rules.animationWindowsOpacityEnabled;
    }
    if (rules.animationWindowsOpacityDurationMs) {
      opacity.durationMs = *rules.animationWindowsOpacityDurationMs;
    }
    if (rules.animationWindowsOpacityCurve) {
      opacity.curve = *rules.animationWindowsOpacityCurve;
    }
    return opacity;
  }

  AnimationConfig::Border ruledBorder(const ResolvedWindowRule& rules) {
    auto border = config().animation.border;
    if (rules.animationBorderEnabled) {
      border.enabled = *rules.animationBorderEnabled;
    }
    if (rules.animationBorderDurationMs) {
      border.durationMs = *rules.animationBorderDurationMs;
    }
    if (rules.animationBorderCurve) {
      border.curve = *rules.animationBorderCurve;
    }
    return border;
  }

  AnimationConfig::DimUnfocused ruledDimUnfocused(const ResolvedWindowRule& rules) {
    auto dim = config().animation.dimUnfocused;
    if (rules.animationDimUnfocusedEnabled) {
      dim.enabled = *rules.animationDimUnfocusedEnabled;
    }
    if (rules.animationDimUnfocusedDurationMs) {
      dim.durationMs = *rules.animationDimUnfocusedDurationMs;
    }
    if (rules.animationDimUnfocusedCurve) {
      dim.curve = *rules.animationDimUnfocusedCurve;
    }
    if (rules.animationDimUnfocusedDim) {
      dim.dim = *rules.animationDimUnfocusedDim;
    }
    return dim;
  }

  const std::string* ruledEffect(const ResolvedWindowRule& rules, AnimationEvent event) {
    switch (event) {
    case AnimationEvent::WindowsIn:
      return rules.animationWindowsInEffect ? &*rules.animationWindowsInEffect : nullptr;
    case AnimationEvent::WindowsMove:
      return rules.animationWindowsMoveEffect ? &*rules.animationWindowsMoveEffect : nullptr;
    case AnimationEvent::Border:
      return rules.animationBorderEffect ? &*rules.animationBorderEffect : nullptr;
    case AnimationEvent::DimUnfocused:
      return rules.animationDimUnfocusedEffect ? &*rules.animationDimUnfocusedEffect : nullptr;
    default:
      return nullptr;
    }
  }

  bool RuleFade::steer(AnimatedValue& value, double target) const {
    if (animate && focusChanged && value.target() != target) {
      value.tick(nowMsec);
      value.retarget(target, animation.durationMs, animation.curve);
      value.tick(nowMsec);
      return true;
    }
    if (!animate || value.target() != target) {
      value.snap(target);
    }
    return false;
  }

} // namespace umbriel
