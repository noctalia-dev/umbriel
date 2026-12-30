#pragma once

#include "core/color.h"
#include "core/easing.h"

#include <array>
#include <cstdint>

namespace umbriel {

  // An RGBA color owned by the animated object, interpolated in OkLab and ticked like AnimatedValue.
  class AnimatedColor {
  public:
    AnimatedColor() = default;
    explicit AnimatedColor(const std::array<float, 4>& initialColor)
        : m_from(initialColor), m_target(initialColor), m_current(initialColor), m_fromOkLab(srgbToOkLab(initialColor)),
          m_targetOkLab(m_fromOkLab) {}

    // Snap immediately to target color
    void snap(const std::array<float, 4>& color);

    // Retargeting
    void retarget(const std::array<float, 4>& to, int durationMs, Easing easing = Easing::EaseOutCubic);
    void retarget(const std::array<float, 4>& to, int durationMs, const AnimationCurve& curve);

    // Advances the color animation
    bool tick(double nowMsec);

    const std::array<float, 4>& current() const { return m_current; }
    const std::array<float, 4>& target() const { return m_target; }
    const std::array<float, 4>& from() const { return m_from; }
    bool animating() const { return m_animating; }
    const AnimationCurve& curve() const { return m_curve; }
    double progress() const { return m_progress; }
    uint64_t durationMs() const { return m_durationMsec; }
    uint64_t transitionId() const { return m_transitionId; }
    const std::array<float, 4>& shaderSeed() const { return m_shaderSeed; }

  private:
    std::array<float, 4> m_from{0.0F, 0.0F, 0.0F, 1.0F};
    std::array<float, 4> m_target{0.0F, 0.0F, 0.0F, 1.0F};
    std::array<float, 4> m_current{0.0F, 0.0F, 0.0F, 1.0F};
    OkLab m_fromOkLab;
    OkLab m_targetOkLab;
    double m_progress = 1.0; // linear fraction as of the last tick(); 1.0 when never animating
    double m_startMsec = 0;
    uint64_t m_durationMsec = 1;
    uint64_t m_transitionId = 0;
    std::array<float, 4> m_shaderSeed{};
    AnimationCurve m_curve{.easing = Easing::EaseOutCubic};
    bool m_animating = false;
  };

} // namespace umbriel
