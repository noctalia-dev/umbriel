#pragma once

#include "core/easing.h"
#include "core/spring.h"

#include <array>
#include <cstdint>
#include <optional>

namespace umbriel {

  // A single animatable scalar owned by the animated object. The owner ticks it from the central tick and reads
  // current() to drive its scene state. Retargeting mid-flight restarts the curve from the current value, so there is
  // no cancel bookkeeping and no snapping when a target changes.
  class AnimatedValue {
  public:
    AnimatedValue() = default;
    explicit AnimatedValue(double initialValue)
        : m_from(initialValue), m_target(initialValue), m_current(initialValue) {}

    // current = target = value; stops animating.
    void snap(double value);

    // Retargeting: always animates, even when `to` equals current(), so completion is always
    // observable via a final tick. Restarts smoothly from current with the full duration. A spring curve replaces
    // `durationMs` with its own springDurationMs(), because its parameters already define the timescale.
    void retarget(double to, int durationMs, Easing easing = Easing::EaseOutCubic);
    void retarget(double to, int durationMs, const AnimationCurve& curve);
    // Physics spring: continues from the current value with `initialVelocity` in units per second and settles when
    // the solver reaches the target. Retargeting runs the same solver, but from rest over a precomputed duration.
    void settleSpring(double to, const SpringConfig& spring, double initialVelocity = 0.0);
    static constexpr double kAlphaQuantizationSteps = 255.0;
    // Stop a physics spring once its remaining energy cannot leave the projected target's pixel rounding cell. Returns
    // true only when the spring was finished. The solver remains untouched while any visible motion is still possible.
    [[nodiscard]] bool finishSpringTail(double pixelsPerUnit);
    // Stop a spring (physics or duration-based) once its remaining displacement bound is below half a quantized step
    // (e.g. stepsPerUnit = 255.0 for 8-bit alpha). Returns true only when the spring was finished.
    bool finishQuantizedSpringTail(double stepsPerUnit);
    // Seed the animation start clock (e.g. from the latest vblank) so the first tick advances immediately instead of
    // stalling for one frame at elapsed = 0. No-op if not animating or already started.
    void seedStartMsec(double startMsec);
    // Interpolate physical-pixel-aligned endpoints without changing the logical solver.
    // A retarget starts at the last presentation. At rest, rendering owns endpoint alignment.
    // Explicit pixel endpoints are relative to origin, e.g. the output's exact final pixel.
    double pixelAlignedCurrent(
        double pixelsPerUnit, double origin = 0.0, std::optional<double> targetPixels = std::nullopt,
        std::optional<double> fromPixels = std::nullopt
    ) const;
    // Callers combining multiple values into one edge can share its half-pixel rounding margin.
    [[nodiscard]] bool finishPixelAlignedSpringTail(
        double pixelsPerUnit, double origin = 0.0, std::optional<double> targetPixels = std::nullopt,
        std::optional<double> fromPixels = std::nullopt, double roundingMarginPixels = 0.5
    );
    // Shift from, current and target by the same amount, keeping any motion intact. For a coordinate space that is
    // renumbered under a running animation.
    void translate(double delta);

    // Advances the value. Returns true when the value was animating at entry (i.e. the owner must apply current()). The
    // call that reaches the target returns true and leaves animating() false, so owners detect completion as (tick(now)
    // && !animating()).
    bool tick(double nowMsec);

    double current() const { return m_current; }
    double presentedCurrent() const { return m_animating ? m_lastPixelAlignedCurrent.value_or(m_current) : m_current; }
    double target() const { return m_target; }
    double from() const { return m_from; }
    bool animating() const { return m_animating; }
    const AnimationCurve& curve() const { return m_curve; }
    double velocity() const { return m_velocity; }
    double progress() const { return m_progress; }
    uint64_t durationMs() const { return m_durationMsec; }
    uint64_t transitionId() const { return m_transitionId; }
    const std::array<float, 4>& shaderSeed() const { return m_shaderSeed; }

  private:
    double m_from = 0.0;
    double m_target = 0.0;
    double m_current = 0.0;
    double m_velocity = 0.0;
    double m_initialVelocity = 0.0;
    std::optional<double> m_pixelAlignedFrom;
    mutable std::optional<double> m_lastPixelAlignedCurrent;
    mutable double m_pixelAlignmentScale = 1.0;
    mutable double m_pixelAlignmentOrigin = 0.0;
    mutable std::optional<double> m_pixelAlignmentTargetPixels;
    double m_progress = 1.0; // linear fraction as of the last tick(); 1.0 when never animating
    double m_startMsec = 0;  // 0 = clock starts on the first tick
    double m_lastTickMsec = 0;
    uint64_t m_durationMsec = 1;
    uint64_t m_transitionId = 0;
    std::array<float, 4> m_shaderSeed{};
    AnimationCurve m_curve{.easing = Easing::EaseOutCubic};
    bool m_animating = false;
    // Set by settleSpring(): tick() runs the physics solver instead of the duration curve.
    bool m_physics = false;
  };

} // namespace umbriel
