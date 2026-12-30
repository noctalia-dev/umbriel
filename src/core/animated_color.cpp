#include "core/animated_color.h"

#include "core/animation_transition.h"

#include <algorithm>
#include <cmath>

namespace umbriel {

  void AnimatedColor::snap(const std::array<float, 4>& color) {
    m_from = color;
    m_target = color;
    m_current = color;
    m_fromOkLab = srgbToOkLab(color);
    m_targetOkLab = m_fromOkLab;
    m_progress = 1.0;
    m_startMsec = 0;
    m_animating = false;
  }

  void AnimatedColor::retarget(const std::array<float, 4>& to, int durationMs, Easing easing) {
    retarget(to, durationMs, AnimationCurve{.easing = easing});
  }

  void AnimatedColor::retarget(const std::array<float, 4>& to, int durationMs, const AnimationCurve& curve) {
    const AnimationTransition transition = beginAnimationTransition();
    m_transitionId = transition.id;
    m_shaderSeed = transition.seed;
    m_from = m_current;
    m_target = to;
    m_fromOkLab = srgbToOkLab(m_from);
    m_targetOkLab = srgbToOkLab(m_target);
    m_durationMsec = curveDurationMs(curve, durationMs);
    m_curve = curve;
    m_startMsec = 0;
    m_progress = 0.0;
    m_animating = true;
  }

  bool AnimatedColor::tick(double nowMsec) {
    if (!m_animating) {
      return false;
    }
    if (m_startMsec == 0) {
      m_startMsec = nowMsec;
    }

    const double elapsed = std::max(0.0, nowMsec - m_startMsec);
    const double linear = std::clamp(elapsed / static_cast<double>(m_durationMsec), 0.0, 1.0);
    m_progress = linear;

    if (linear >= 1.0) {
      m_current = m_target;
      m_animating = false;
      return true;
    }

    const auto eased = static_cast<float>(evaluateCurve(m_curve, linear));
    const OkLab interpolated = interpolateOkLab(m_fromOkLab, m_targetOkLab, eased);
    const float alpha = std::lerp(m_from[3], m_target[3], eased);
    m_current = okLabToSrgb(interpolated, alpha);

    return true;
  }

} // namespace umbriel
