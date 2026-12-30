#include "core/animated_value.h"

#include "core/animation_transition.h"

#include <algorithm>
#include <cmath>

namespace umbriel {

  void AnimatedValue::snap(double value) {
    m_from = value;
    m_target = value;
    m_current = value;
    m_velocity = 0.0;
    m_initialVelocity = 0.0;
    m_pixelAlignedFrom.reset();
    m_lastPixelAlignedCurrent.reset();
    m_pixelAlignmentTargetPixels.reset();
    m_progress = 1.0;
    m_startMsec = 0;
    m_animating = false;
    m_physics = false;
  }

  void AnimatedValue::retarget(double to, int durationMs, Easing easing) {
    retarget(to, durationMs, AnimationCurve{.easing = easing});
  }

  void AnimatedValue::retarget(double to, int durationMs, const AnimationCurve& curve) {
    // A spring interrupted mid-flight continues from its current speed instead of restarting from rest, so a new target
    // bends the motion rather than stopping it for a frame.
    if (curve.easing == Easing::Spring && m_animating && m_velocity != 0.0 && std::isfinite(m_velocity)) {
      settleSpring(to, curve.spring, m_velocity);
      return;
    }
    const AnimationTransition transition = beginAnimationTransition();
    m_transitionId = transition.id;
    m_shaderSeed = transition.seed;
    m_pixelAlignedFrom = m_animating ? m_lastPixelAlignedCurrent : std::nullopt;
    m_from = m_current;
    m_target = to;
    m_durationMsec = curveDurationMs(curve, durationMs);
    m_curve = curve;
    m_startMsec = 0;
    m_progress = 0.0;
    m_animating = true;
    m_physics = false;
    m_initialVelocity = 0.0;
    m_velocity = 0.0;
  }

  void AnimatedValue::settleSpring(double to, const SpringConfig& spring, double initialVelocity) {
    const AnimationTransition transition = beginAnimationTransition();
    m_transitionId = transition.id;
    m_shaderSeed = transition.seed;
    m_pixelAlignedFrom = m_animating ? m_lastPixelAlignedCurrent : std::nullopt;
    m_from = m_current;
    m_target = to;
    m_curve = AnimationCurve{.easing = Easing::Spring, .spring = spring};
    m_initialVelocity = initialVelocity;
    m_velocity = initialVelocity;
    m_startMsec = 0;
    m_progress = 0.0;
    m_animating = true;
    m_physics = true;
  }

  bool AnimatedValue::finishSpringTail(double pixelsPerUnit) {
    return m_physics && finishQuantizedSpringTail(pixelsPerUnit);
  }

  bool AnimatedValue::finishQuantizedSpringTail(double stepsPerUnit) {
    if (!m_animating || m_curve.easing != Easing::Spring || !std::isfinite(stepsPerUnit) || stepsPerUnit <= 0.0) {
      return false;
    }
    const double targetSteps = m_target * stepsPerUnit;
    if (!std::isfinite(targetSteps)) {
      return false;
    }
    const double roundedTarget = std::round(targetSteps);
    const double roundingMargin = 0.5 - std::abs(targetSteps - roundedTarget);
    const double remaining = springDisplacementBound(m_current, m_target, m_velocity, m_curve.spring) * stepsPerUnit;
    if (!std::isfinite(remaining) || roundingMargin <= 0.0 || remaining >= roundingMargin) {
      return false;
    }
    snap(m_target);
    return true;
  }

  void AnimatedValue::seedStartMsec(double startMsec) {
    if (m_animating && m_startMsec == 0 && std::isfinite(startMsec) && startMsec > 0.0) {
      m_startMsec = startMsec;
    }
  }

  double AnimatedValue::pixelAlignedCurrent(
      double pixelsPerUnit, double origin, std::optional<double> exactTargetPixels,
      std::optional<double> exactFromPixels
  ) const {
    if (!m_animating || !std::isfinite(pixelsPerUnit) || pixelsPerUnit <= 0.0 || !std::isfinite(origin)) {
      m_lastPixelAlignedCurrent.reset();
      return m_current;
    }
    const double fromPixels = m_pixelAlignedFrom
        ? (*m_pixelAlignedFrom - origin) * pixelsPerUnit
        : exactFromPixels.value_or(std::round((m_from - origin) * pixelsPerUnit));
    const double targetPixels = exactTargetPixels.value_or(std::round((m_target - origin) * pixelsPerUnit));
    if (!std::isfinite(fromPixels) || !std::isfinite(targetPixels)) {
      m_lastPixelAlignedCurrent.reset();
      return m_current;
    }
    const double span = m_target - m_from;
    const double alignedTarget = origin + targetPixels / pixelsPerUnit;
    double presented;
    if (span == 0.0) {
      // A same-target release can carry velocity or a distinct presented starting edge.
      if (m_pixelAlignedFrom && m_physics) {
        const double elapsed = m_startMsec == 0.0 ? 0.0 : std::max(0.0, m_lastTickMsec - m_startMsec);
        presented = solveSpringPhysics(
            *m_pixelAlignedFrom, alignedTarget, m_initialVelocity, elapsed / 1000.0, m_curve.spring, nullptr
        );
      } else if (!m_physics) {
        presented = std::lerp(origin + fromPixels / pixelsPerUnit, alignedTarget, evaluateCurve(m_curve, m_progress));
      } else {
        presented = m_current - m_target + alignedTarget;
      }
    } else {
      presented = origin + std::lerp(fromPixels, targetPixels, (m_current - m_from) / span) / pixelsPerUnit;
    }
    m_lastPixelAlignedCurrent = presented;
    m_pixelAlignmentScale = pixelsPerUnit;
    m_pixelAlignmentOrigin = origin;
    m_pixelAlignmentTargetPixels = exactTargetPixels;
    return presented;
  }

  bool AnimatedValue::finishPixelAlignedSpringTail(
      double pixelsPerUnit, double origin, std::optional<double> exactTargetPixels,
      std::optional<double> exactFromPixels, double roundingMarginPixels
  ) {
    if (!m_animating
        || !m_physics
        || !std::isfinite(pixelsPerUnit)
        || pixelsPerUnit <= 0.0
        || !std::isfinite(origin)
        || !std::isfinite(roundingMarginPixels)
        || roundingMarginPixels <= 0.0) {
      return false;
    }
    const double span = m_target - m_from;
    const double fromPixels = m_pixelAlignedFrom
        ? (*m_pixelAlignedFrom - origin) * pixelsPerUnit
        : exactFromPixels.value_or(std::round((m_from - origin) * pixelsPerUnit));
    const double targetPixels = exactTargetPixels.value_or(std::round((m_target - origin) * pixelsPerUnit));
    if (!std::isfinite(fromPixels) || !std::isfinite(targetPixels)) {
      return false;
    }
    const double presentedScale = span == 0.0 ? pixelsPerUnit : std::abs((targetPixels - fromPixels) / span);
    double remaining = springDisplacementBound(m_current, m_target, m_velocity, m_curve.spring) * presentedScale;
    if (span == 0.0 && m_pixelAlignedFrom) {
      const double alignedTarget = origin + targetPixels / pixelsPerUnit;
      const double elapsed = m_startMsec == 0.0 ? 0.0 : std::max(0.0, m_lastTickMsec - m_startMsec);
      double velocity = 0.0;
      const double presented = solveSpringPhysics(
          *m_pixelAlignedFrom, alignedTarget, m_initialVelocity, elapsed / 1000.0, m_curve.spring, &velocity
      );
      remaining = springDisplacementBound(presented, alignedTarget, velocity, m_curve.spring) * pixelsPerUnit;
    }
    // Aligned endpoints own a whole half-pixel rounding cell even when the logical target does not.
    // A composed edge may reserve part of that cell for another animation.
    if (!std::isfinite(remaining) || remaining >= std::min(0.5, roundingMarginPixels)) {
      return false;
    }
    snap(m_target);
    return true;
  }

  void AnimatedValue::translate(double delta) {
    m_from += delta;
    m_target += delta;
    m_current += delta;
    if (m_pixelAlignedFrom) {
      *m_pixelAlignedFrom += delta;
    }
    if (m_lastPixelAlignedCurrent) {
      *m_lastPixelAlignedCurrent += delta;
    }
    m_pixelAlignmentOrigin += delta;
  }

  bool AnimatedValue::tick(double nowMsec) {
    if (!m_animating) {
      return false;
    }
    if (m_startMsec == 0) {
      m_startMsec = nowMsec;
    }

    const double elapsed = std::max(0.0, nowMsec - m_startMsec);
    m_lastTickMsec = nowMsec;

    if (m_physics) {
      double velocity = 0.0;
      m_current = solveSpringPhysics(m_from, m_target, m_initialVelocity, elapsed / 1000.0, m_curve.spring, &velocity);
      m_velocity = velocity;
      const double span = m_target - m_from;
      m_progress = span != 0.0 ? std::clamp((m_current - m_from) / span, 0.0, 1.0) : 1.0;
      if (m_current == m_target && velocity == 0.0) {
        if (span == 0.0 && m_pixelAlignedFrom) {
          const double alignedTarget = m_pixelAlignmentOrigin
              + m_pixelAlignmentTargetPixels.value_or(
                    std::round((m_target - m_pixelAlignmentOrigin) * m_pixelAlignmentScale)
                ) / m_pixelAlignmentScale;
          double presentedVelocity = 0.0;
          const double presented = solveSpringPhysics(
              *m_pixelAlignedFrom, alignedTarget, m_initialVelocity, elapsed / 1000.0, m_curve.spring,
              &presentedVelocity
          );
          if (presented != alignedTarget || presentedVelocity != 0.0) {
            return true;
          }
        }
        m_progress = 1.0;
        m_animating = false;
      }
      return true;
    }

    const double linear = std::clamp(elapsed / static_cast<double>(m_durationMsec), 0.0, 1.0);
    m_progress = linear;

    if (linear >= 1.0) {
      m_current = m_target;
      m_velocity = 0.0;
      m_animating = false;
      return true;
    }

    const double eased = evaluateCurve(m_curve, linear);
    m_current = m_from + (m_target - m_from) * eased;

    // The curve's slope at this instant, in units per second, measured over one millisecond of curve time.
    const double stepMs = 1.0;
    const double before = std::max(0.0, linear - stepMs / static_cast<double>(m_durationMsec));
    const double sloped = linear - before;
    m_velocity = sloped > 0.0
        ? (m_target - m_from) * (eased - evaluateCurve(m_curve, before)) / (sloped * m_durationMsec / 1000.0)
        : 0.0;

    return true;
  }

} // namespace umbriel
