#pragma once

#include "core/easing.h"

#include <optional>
#include <string_view>

namespace umbriel {

  // The ranges a written curve may use, whichever syntax declares it.
  bool validBezier(const BezierCurve& curve);
  bool validSpring(const SpringConfig& spring);

  // A built-in curve name (case and separators ignored), `x1, y1, x2, y2`, or `spring: damping, stiffness`.
  std::optional<AnimationCurve> parseCurveText(std::string_view text);

} // namespace umbriel
