#include "core/curve_parse.h"

#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <span>
#include <string>

namespace umbriel {

  namespace {
    struct NamedCurve {
      std::string_view name;
      AnimationCurve curve;
    };

    // Names are lowercase without separators, as normalizeName() produces them.
    constexpr auto kNamedCurves = std::to_array<NamedCurve>({
        {"linear", {.easing = Easing::Linear}},
        {"easeinsine", {.easing = Easing::EaseInSine}},
        {"easeoutsine", {.easing = Easing::EaseOutSine}},
        {"easeinoutsine", {.easing = Easing::EaseInOutSine}},
        {"easeinquad", {.easing = Easing::EaseInQuad}},
        {"easeoutquad", {.easing = Easing::EaseOutQuad}},
        {"easeinoutquad", {.easing = Easing::EaseInOutQuad}},
        {"quad", {.easing = Easing::EaseOutQuad}},
        {"easeincubic", {.easing = Easing::EaseInCubic}},
        {"easeoutcubic", {.easing = Easing::EaseOutCubic}},
        {"easeinoutcubic", {.easing = Easing::EaseInOutCubic}},
        {"cubic", {.easing = Easing::EaseOutCubic}},
        {"ease", {.easing = Easing::EaseOutCubic}},
        {"easein", {.easing = Easing::EaseInCubic}},
        {"easeout", {.easing = Easing::EaseOutCubic}},
        {"easeinout", {.easing = Easing::EaseInOutCubic}},
        {"easeinquart", {.easing = Easing::EaseInQuart}},
        {"easeoutquart", {.easing = Easing::EaseOutQuart}},
        {"easeinoutquart", {.easing = Easing::EaseInOutQuart}},
        {"quart", {.easing = Easing::EaseOutQuart}},
        {"easeinquint", {.easing = Easing::EaseInQuint}},
        {"easeoutquint", {.easing = Easing::CustomBezier, .bezier = {.x1 = 0.23, .y1 = 1.0, .x2 = 0.32, .y2 = 1.0}}},
        {"easeinoutquint", {.easing = Easing::EaseInOutQuint}},
        {"quint", {.easing = Easing::EaseOutQuint}},
        {"easeinexpo", {.easing = Easing::EaseInExpo}},
        {"easeoutexpo", {.easing = Easing::EaseOutExpo}},
        {"easeinoutexpo", {.easing = Easing::EaseInOutExpo}},
        {"expo", {.easing = Easing::EaseOutExpo}},
        {"easeincirc", {.easing = Easing::EaseInCirc}},
        {"easeoutcirc", {.easing = Easing::EaseOutCirc}},
        {"easeinoutcirc", {.easing = Easing::EaseInOutCirc}},
        {"circ", {.easing = Easing::EaseOutCirc}},
        {"easeinback", {.easing = Easing::EaseInBack}},
        {"easeoutback", {.easing = Easing::EaseOutBack}},
        {"easeinoutback", {.easing = Easing::EaseInOutBack}},
        {"back", {.easing = Easing::EaseOutBack}},
        {"overshoot", {.easing = Easing::EaseOutBack}},
        {"easeinelastic", {.easing = Easing::EaseInElastic}},
        {"easeoutelastic", {.easing = Easing::EaseOutElastic}},
        {"easeinoutelastic", {.easing = Easing::EaseInOutElastic}},
        {"elastic", {.easing = Easing::EaseOutElastic}},
        {"easeinbounce", {.easing = Easing::EaseInBounce}},
        {"easeoutbounce", {.easing = Easing::EaseOutBounce}},
        {"easeinoutbounce", {.easing = Easing::EaseInOutBounce}},
        {"bounce", {.easing = Easing::EaseOutBounce}},
        {"snappy", {.easing = Easing::Snappy}},
        {"default", {.easing = Easing::Snappy}},
        {"defaultspring", {.easing = Easing::Spring, .spring = {.damping = 0.75, .stiffness = 100.0}}},
        {"bouncy", {.easing = Easing::Spring, .spring = {.damping = 0.5, .stiffness = 120.0}}},
        {"smooth", {.easing = Easing::Spring, .spring = {.damping = 0.9, .stiffness = 90.0}}},
        {"stiff", {.easing = Easing::Spring, .spring = {.damping = 0.8, .stiffness = 200.0}}},
    });

    bool isSpace(char ch) { return std::isspace(static_cast<unsigned char>(ch)) != 0; }

    std::string_view trimmed(std::string_view text) {
      while (!text.empty() && isSpace(text.front())) {
        text.remove_prefix(1);
      }
      while (!text.empty() && isSpace(text.back())) {
        text.remove_suffix(1);
      }
      return text;
    }

    std::string normalizeName(std::string_view name) {
      std::string out;
      out.reserve(name.size());
      for (const char ch : name) {
        if (ch != '_' && ch != '-' && ch != ' ') {
          out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
        }
      }
      return out;
    }

    // Comma-separated numbers filling `out`, with nothing but whitespace after the last.
    bool readNumbers(const char* cursor, std::span<double> out) {
      for (std::size_t i = 0; i < out.size(); ++i) {
        if (i > 0) {
          while (isSpace(*cursor)) {
            ++cursor;
          }
          if (*cursor != ',') {
            return false;
          }
          ++cursor;
        }
        char* end = nullptr;
        out[i] = std::strtod(cursor, &end);
        if (end == cursor) {
          return false;
        }
        cursor = end;
      }
      while (isSpace(*cursor)) {
        ++cursor;
      }
      return *cursor == '\0';
    }
  } // namespace

  bool validBezier(const BezierCurve& curve) {
    return curve.x1 >= 0.0
        && curve.x1 <= 1.0
        && curve.x2 >= 0.0
        && curve.x2 <= 1.0
        && std::isfinite(curve.y1)
        && std::isfinite(curve.y2);
  }

  bool validSpring(const SpringConfig& spring) {
    return spring.damping >= 0.01 && spring.damping <= 5.0 && spring.stiffness >= 1.0 && spring.stiffness <= 10000.0;
  }

  std::optional<AnimationCurve> parseCurveText(std::string_view text) {
    const std::string value{trimmed(text)};
    const std::string name = normalizeName(value);
    for (const NamedCurve& named : kNamedCurves) {
      if (named.name == name) {
        return named.curve;
      }
    }

    std::array<double, 4> points{};
    if (readNumbers(value.c_str(), points)) {
      const BezierCurve bezier{.x1 = points[0], .y1 = points[1], .x2 = points[2], .y2 = points[3]};
      return validBezier(bezier) ? std::optional{AnimationCurve{.easing = Easing::CustomBezier, .bezier = bezier}}
                                 : std::nullopt;
    }

    constexpr std::string_view kSpringPrefix = "spring:";
    std::array<double, 2> parameters{};
    if (!value.starts_with(kSpringPrefix) || !readNumbers(value.c_str() + kSpringPrefix.size(), parameters)) {
      return std::nullopt;
    }
    const SpringConfig spring{.damping = parameters[0], .stiffness = parameters[1]};
    return validSpring(spring) ? std::optional{AnimationCurve{.easing = Easing::Spring, .spring = spring}}
                               : std::nullopt;
  }

} // namespace umbriel
