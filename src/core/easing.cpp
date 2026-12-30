#include "core/easing.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace umbriel {

  namespace {
    constexpr double kPi = std::numbers::pi;
    constexpr BezierCurve kSnappy{.x1 = 0.05, .y1 = 0.9, .x2 = 0.1, .y2 = 1.05};

    double solveCubicBezier(const BezierCurve& curve, double x) {
      if (x <= 0.0) {
        return 0.0;
      }
      if (x >= 1.0) {
        return 1.0;
      }
      if (!std::isfinite(x)) {
        return 0.0;
      }

      const double cx1 = std::clamp(curve.x1, 0.0, 1.0);
      const double cx2 = std::clamp(curve.x2, 0.0, 1.0);

      const double cx = 3.0 * cx1;
      const double bx = 3.0 * (cx2 - cx1) - cx;
      const double ax = 1.0 - cx - bx;

      const double cy = 3.0 * curve.y1;
      const double by = 3.0 * (curve.y2 - curve.y1) - cy;
      const double ay = 1.0 - cy - by;

      auto evalX = [ax, bx, cx](double t) noexcept { return ((ax * t + bx) * t + cx) * t; };
      auto evalY = [ay, by, cy](double t) noexcept { return ((ay * t + by) * t + cy) * t; };
      auto evalDx = [ax, bx, cx](double t) noexcept { return (3.0 * ax * t + 2.0 * bx) * t + cx; };

      // Newton-Raphson iteration (fast quadratic convergence)
      double t = x;
      for (int i = 0; i < 8; ++i) {
        const double currentX = evalX(t) - x;
        if (std::abs(currentX) < 1e-7) {
          return evalY(t);
        }
        const double dX = evalDx(t);
        if (std::abs(dX) < 1e-6) {
          break;
        }
        const double nextT = t - currentX / dX;
        if (nextT < 0.0 || nextT > 1.0) {
          break;
        }
        t = nextT;
      }

      // Bounded bisection fallback (guaranteed monotonic convergence)
      double minT = 0.0;
      double maxT = 1.0;
      t = x;
      for (int i = 0; i < 12; ++i) {
        const double guessX = evalX(t);
        if (std::abs(guessX - x) < 1e-7) {
          return evalY(t);
        }
        if (x > guessX) {
          minT = t;
        } else {
          maxT = t;
        }
        t = 0.5 * (minT + maxT);
      }
      return evalY(t);
    }

    double easeOutBounce(double t) {
      constexpr double n1 = 7.5625;
      constexpr double d1 = 2.75;
      if (t < 1.0 / d1) {
        return n1 * t * t;
      }
      if (t < 2.0 / d1) {
        t -= 1.5 / d1;
        return n1 * t * t + 0.75;
      }
      if (t < 2.5 / d1) {
        t -= 2.25 / d1;
        return n1 * t * t + 0.9375;
      }
      t -= 2.625 / d1;
      return n1 * t * t + 0.984375;
    }
  } // namespace

  double evaluateCurve(const AnimationCurve& curve, double progress) {
    const double linear = std::clamp(progress, 0.0, 1.0);

    switch (curve.easing) {
    case Easing::Linear:
      return linear;

    // Sine
    case Easing::EaseInSine:
      return 1.0 - std::cos((linear * kPi) / 2.0);
    case Easing::EaseOutSine:
      return std::sin((linear * kPi) / 2.0);
    case Easing::EaseInOutSine:
      return -(std::cos(kPi * linear) - 1.0) / 2.0;

    // Quad
    case Easing::EaseInQuad:
      return linear * linear;
    case Easing::EaseOutQuad: {
      const double remaining = 1.0 - linear;
      return 1.0 - remaining * remaining;
    }
    case Easing::EaseInOutQuad:
      return linear < 0.5 ? 2.0 * linear * linear : 1.0 - std::pow(-2.0 * linear + 2.0, 2) / 2.0;

    // Cubic
    case Easing::EaseInCubic:
      return linear * linear * linear;
    case Easing::EaseOutCubic: {
      const double remaining = 1.0 - linear;
      return 1.0 - remaining * remaining * remaining;
    }
    case Easing::EaseInOutCubic:
      return linear < 0.5 ? 4.0 * linear * linear * linear : 1.0 - std::pow(-2.0 * linear + 2.0, 3) / 2.0;

    // Quart
    case Easing::EaseInQuart:
      return linear * linear * linear * linear;
    case Easing::EaseOutQuart: {
      const double remaining = 1.0 - linear;
      return 1.0 - remaining * remaining * remaining * remaining;
    }
    case Easing::EaseInOutQuart:
      return linear < 0.5 ? 8.0 * linear * linear * linear * linear : 1.0 - std::pow(-2.0 * linear + 2.0, 4) / 2.0;

    // Quint
    case Easing::EaseInQuint:
      return std::pow(linear, 5);
    case Easing::EaseOutQuint: {
      const double remaining = 1.0 - linear;
      return 1.0 - remaining * remaining * remaining * remaining * remaining;
    }
    case Easing::EaseInOutQuint:
      return linear < 0.5 ? 16.0 * std::pow(linear, 5) : 1.0 - std::pow(-2.0 * linear + 2.0, 5) / 2.0;

    // Expo
    case Easing::EaseInExpo:
      return linear <= 0.0 ? 0.0 : std::pow(2.0, 10.0 * linear - 10.0);
    case Easing::EaseOutExpo:
      return linear >= 1.0 ? 1.0 : 1.0 - std::pow(2.0, -10.0 * linear);
    case Easing::EaseInOutExpo:
      if (linear <= 0.0) {
        return 0.0;
      }
      if (linear >= 1.0) {
        return 1.0;
      }
      return linear < 0.5 ? std::pow(2.0, 20.0 * linear - 10.0) / 2.0
                          : (2.0 - std::pow(2.0, -20.0 * linear + 10.0)) / 2.0;

    // Circ
    case Easing::EaseInCirc:
      return 1.0 - std::sqrt(1.0 - std::pow(linear, 2));
    case Easing::EaseOutCirc:
      return std::sqrt(1.0 - std::pow(linear - 1.0, 2));
    case Easing::EaseInOutCirc:
      return linear < 0.5 ? (1.0 - std::sqrt(1.0 - std::pow(2.0 * linear, 2))) / 2.0
                          : (std::sqrt(1.0 - std::pow(-2.0 * linear + 2.0, 2)) + 1.0) / 2.0;

    // Back
    case Easing::EaseInBack: {
      constexpr double c1 = 1.70158;
      constexpr double c3 = c1 + 1.0;
      return c3 * linear * linear * linear - c1 * linear * linear;
    }
    case Easing::EaseOutBack: {
      constexpr double c1 = 1.70158;
      constexpr double c3 = c1 + 1.0;
      const double t = linear - 1.0;
      return 1.0 + c3 * t * t * t + c1 * t * t;
    }
    case Easing::EaseInOutBack: {
      constexpr double c1 = 1.70158 * 1.525;
      constexpr double c2 = c1 + 1.0;
      return linear < 0.5 ? (std::pow(2.0 * linear, 2) * ((c2 + 1.0) * 2.0 * linear - c2)) / 2.0
                          : (std::pow(2.0 * linear - 2.0, 2) * ((c2 + 1.0) * (2.0 * linear - 2.0) + c2) + 2.0) / 2.0;
    }

    // Elastic
    case Easing::EaseInElastic: {
      constexpr double c4 = (2.0 * kPi) / 3.0;
      if (linear <= 0.0) {
        return 0.0;
      }
      if (linear >= 1.0) {
        return 1.0;
      }
      return -std::pow(2.0, 10.0 * linear - 10.0) * std::sin((linear * 10.0 - 10.75) * c4);
    }
    case Easing::EaseOutElastic: {
      constexpr double c4 = (2.0 * kPi) / 3.0;
      if (linear <= 0.0) {
        return 0.0;
      }
      if (linear >= 1.0) {
        return 1.0;
      }
      return std::pow(2.0, -10.0 * linear) * std::sin((linear * 10.0 - 0.75) * c4) + 1.0;
    }
    case Easing::EaseInOutElastic: {
      constexpr double c5 = (2.0 * kPi) / 4.5;
      if (linear <= 0.0) {
        return 0.0;
      }
      if (linear >= 1.0) {
        return 1.0;
      }
      return linear < 0.5
          ? -(std::pow(2.0, 20.0 * linear - 10.0) * std::sin((20.0 * linear - 11.125) * c5)) / 2.0
          : (std::pow(2.0, -20.0 * linear + 10.0) * std::sin((20.0 * linear - 11.125) * c5)) / 2.0 + 1.0;
    }

    // Bounce
    case Easing::EaseInBounce:
      return 1.0 - easeOutBounce(1.0 - linear);
    case Easing::EaseOutBounce:
      return easeOutBounce(linear);
    case Easing::EaseInOutBounce:
      return linear < 0.5 ? (1.0 - easeOutBounce(1.0 - 2.0 * linear)) / 2.0
                          : (1.0 + easeOutBounce(2.0 * linear - 1.0)) / 2.0;

    case Easing::Snappy:
      return solveCubicBezier(kSnappy, linear);

    case Easing::CustomBezier:
      return solveCubicBezier(curve.bezier, linear);

    case Easing::Spring: {
      // Physics over the spring's own settle time, so damping shapes the response while stiffness and mass set how
      // long it takes. Normalized time would cancel both, leaving damping as the only observable parameter.
      const double seconds = linear * static_cast<double>(springDurationMs(curve.spring)) / 1000.0;
      return solveSpringPhysics(0.0, 1.0, 0.0, seconds, curve.spring);
    }
    }

    return linear;
  }

  uint64_t curveDurationMs(const AnimationCurve& curve, int durationMs) {
    return static_cast<uint64_t>(
        curve.easing == Easing::Spring ? springDurationMs(curve.spring) : std::max(1, durationMs)
    );
  }

} // namespace umbriel
