#pragma once

namespace umbriel {

  struct SpringConfig {
    double damping = 0.75;
    double stiffness = 100.0;
    double mass = 1.0;
    bool operator==(const SpringConfig&) const = default;
  };

  // Wall-clock length of a spring curve: the time a unit step from rest needs to settle within
  // a ten-thousandth of its target. Stiffness and mass set that timescale, damping only the shape, so a spring
  // curve owns its duration and the configured duration_ms does not apply to it. Clamped to the duration_ms range.
  int springDurationMs(const SpringConfig& config);
  double solveSpringPhysics(
      double from, double to, double velocity, double elapsedSec, const SpringConfig& config,
      double* outVelocity = nullptr
  );
  // Upper bound on the displacement a damped spring can reach from its current position and velocity. The bound is
  // expressed in the same units as current and target and follows from the spring's remaining mechanical energy.
  double springDisplacementBound(double current, double target, double velocity, const SpringConfig& config);

} // namespace umbriel
