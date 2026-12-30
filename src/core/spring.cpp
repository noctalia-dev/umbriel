#include "core/spring.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace umbriel {

  namespace {
    // Energy the unit step may keep and still count as settled, in target units. Matches the residual
    // solveSpringPhysics itself treats as arrived.
    constexpr double kSpringSettleEpsilon = 1e-4;
    // A spring's derived duration stays inside the duration_ms range a configured event accepts.
    constexpr int kSpringMinDurationMs = 1;
    constexpr int kSpringMaxDurationMs = 10000;

    struct SpringConstants {
      double mass;
      double stiffness;
    };

    // Finite and positive, so the solver never divides by zero.
    SpringConstants usableConstants(const SpringConfig& config) {
      return {
          .mass = std::max(1e-4, std::isfinite(config.mass) ? config.mass : 1.0),
          .stiffness = std::max(1e-4, std::isfinite(config.stiffness) ? config.stiffness : 100.0),
      };
    }
  } // namespace

  int springDurationMs(const SpringConfig& config) {
    thread_local SpringConfig cachedConfig{};
    thread_local int cachedMs = 0;
    if (cachedMs != 0 && config == cachedConfig) {
      return cachedMs;
    }

    const auto [mass, stiffness] = usableConstants(config);
    // Remaining mechanical energy of the unit step, which decays monotonically, so the settle time is bisectable.
    const auto remaining = [&config, mass, stiffness](double seconds) {
      double velocity = 0.0;
      const double position = solveSpringPhysics(0.0, 1.0, 0.0, seconds, config, &velocity);
      return std::hypot(1.0 - position, velocity * std::sqrt(mass / stiffness));
    };

    constexpr double kMaxSeconds = static_cast<double>(kSpringMaxDurationMs) / 1000.0;
    double settled = std::min(kMaxSeconds, std::sqrt(mass / stiffness));
    while (settled < kMaxSeconds && remaining(settled) > kSpringSettleEpsilon) {
      settled = std::min(kMaxSeconds, settled * 2.0);
    }
    int durationMs = kSpringMaxDurationMs;
    if (remaining(settled) <= kSpringSettleEpsilon) {
      double unsettled = 0.0;
      for (int i = 0; i < 40; ++i) {
        const double middle = 0.5 * (unsettled + settled);
        if (remaining(middle) > kSpringSettleEpsilon) {
          unsettled = middle;
        } else {
          settled = middle;
        }
      }
      durationMs = static_cast<int>(std::ceil(settled * 1000.0));
    }

    cachedConfig = config;
    cachedMs = std::clamp(durationMs, kSpringMinDurationMs, kSpringMaxDurationMs);
    return cachedMs;
  }

  double solveSpringPhysics(
      double from, double to, double velocity, double elapsedSec, const SpringConfig& config, double* outVelocity
  ) {
    if (!std::isfinite(from) || !std::isfinite(to) || !std::isfinite(velocity)) {
      if (outVelocity != nullptr) {
        *outVelocity = 0.0;
      }
      return to;
    }
    if (elapsedSec <= 0.0) {
      if (outVelocity != nullptr) {
        *outVelocity = velocity;
      }
      return from;
    }

    const auto [mass, stiffness] = usableConstants(config);
    const double w0 = std::sqrt(stiffness / mass);
    const double zeta = std::max(0.0, std::isfinite(config.damping) ? config.damping : 0.75);
    const double beta = zeta * w0;
    const double x0 = from - to;
    const double v0 = velocity;
    const double t = elapsedSec;
    const double env = std::exp(-beta * t);

    double posOffset = 0.0;
    double vel = 0.0;

    if (std::abs(zeta - 1.0) < 1e-5) {
      // Critically damped
      posOffset = env * (x0 + (v0 + w0 * x0) * t);
      vel = env * (v0 - (v0 + w0 * x0) * w0 * t);
    } else if (zeta < 1.0) {
      // Underdamped
      const double wd = w0 * std::sqrt(1.0 - zeta * zeta);
      const double sinVal = std::sin(wd * t);
      const double cosVal = std::cos(wd * t);
      const double c2 = (v0 + beta * x0) / wd;
      posOffset = env * (x0 * cosVal + c2 * sinVal);
      vel = env * ((v0 * cosVal) - (x0 * wd + beta * c2) * sinVal);
    } else {
      // Overdamped
      const double wd = w0 * std::sqrt(zeta * zeta - 1.0);
      const double sinhVal = std::sinh(wd * t);
      const double coshVal = std::cosh(wd * t);
      const double c2 = (v0 + beta * x0) / wd;
      posOffset = env * (x0 * coshVal + c2 * sinhVal);
      vel = env * (v0 * coshVal + (x0 * wd - beta * c2) * sinhVal);
    }

    if (std::abs(posOffset) < 1e-4 && std::abs(vel) < 1e-4) {
      if (outVelocity != nullptr) {
        *outVelocity = 0.0;
      }
      return to;
    }

    if (outVelocity != nullptr) {
      *outVelocity = vel;
    }
    return to + posOffset;
  }

  double springDisplacementBound(double current, double target, double velocity, const SpringConfig& config) {
    if (!std::isfinite(current) || !std::isfinite(target) || !std::isfinite(velocity)) {
      return std::numeric_limits<double>::infinity();
    }
    const auto [mass, stiffness] = usableConstants(config);
    return std::hypot(current - target, velocity * std::sqrt(mass / stiffness));
  }

} // namespace umbriel
