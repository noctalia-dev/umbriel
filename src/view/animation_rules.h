#pragma once

#include "config/config.h"

#include <optional>
#include <string>

namespace umbriel {

  class AnimatedValue;
  enum class AnimationEvent : unsigned;
  struct CloseSnapshotOverrides;
  struct ResolvedWindowRule;

  // [animation] settings with a window's rules laid over them.
  AnimationConfig::WindowsIn ruledWindowsIn(const ResolvedWindowRule& rules);
  // Null when closing is not animated.
  std::optional<CloseSnapshotOverrides> ruledWindowsOut(const ResolvedWindowRule& rules);
  AnimationConfig::WindowsMove ruledWindowsMove(const ResolvedWindowRule& rules);
  AnimationConfig::WindowsResize ruledWindowsResize(const ResolvedWindowRule& rules);
  AnimationConfig::WindowsOpacity ruledWindowsOpacity(const ResolvedWindowRule& rules);
  AnimationConfig::Border ruledBorder(const ResolvedWindowRule& rules);
  AnimationConfig::DimUnfocused ruledDimUnfocused(const ResolvedWindowRule& rules);
  // The effect the rules select for `event`; null leaves the configured one.
  const std::string* ruledEffect(const ResolvedWindowRule& rules, AnimationEvent event);

  // How a value the rules set moves to a new one: faded when the focus changed the rules, at once otherwise.
  struct RuleFade {
    AnimationConfig::WindowsOpacity animation;
    double nowMsec = 0;
    bool animate = false;
    bool focusChanged = false;

    // True when a fade started.
    bool steer(AnimatedValue& value, double target) const;
  };

} // namespace umbriel
