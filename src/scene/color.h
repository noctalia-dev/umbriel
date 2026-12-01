#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>

namespace umbriel {
  struct OkLab {
    float lightness = 0.0F;
    float a = 0.0F;
    float b = 0.0F;
    bool operator==(const OkLab&) const = default;
  };

  namespace color_detail {
    inline float srgbToLinear(float component) {
      const float clamped = std::clamp(component, 0.0F, 1.0F);
      return clamped <= 0.04045F ? clamped / 12.92F : std::pow((clamped + 0.055F) / 1.055F, 2.4F);
    }

    inline float linearToSrgb(float component) {
      const float clamped = std::clamp(component, 0.0F, 1.0F);
      return clamped <= 0.0031308F ? clamped * 12.92F : 1.055F * std::pow(clamped, 1.0F / 2.4F) - 0.055F;
    }
  } // namespace color_detail

  inline OkLab srgbToOkLab(const std::array<float, 4>& color) {
    const float red = color_detail::srgbToLinear(color[0]);
    const float green = color_detail::srgbToLinear(color[1]);
    const float blue = color_detail::srgbToLinear(color[2]);

    const float l = 0.4122214708F * red + 0.5363325363F * green + 0.0514459929F * blue;
    const float m = 0.2119034982F * red + 0.6806995451F * green + 0.1073969566F * blue;
    const float s = 0.0883024619F * red + 0.2817188376F * green + 0.6299787005F * blue;

    const float lRoot = std::cbrt(l);
    const float mRoot = std::cbrt(m);
    const float sRoot = std::cbrt(s);
    return {
        .lightness = 0.2104542553F * lRoot + 0.7936177850F * mRoot - 0.0040720468F * sRoot,
        .a = 1.9779984951F * lRoot - 2.4285922050F * mRoot + 0.4505937099F * sRoot,
        .b = 0.0259040371F * lRoot + 0.7827717662F * mRoot - 0.8086757660F * sRoot,
    };
  }

  inline std::array<float, 4> okLabToSrgb(const OkLab& color, float alpha) {
    const float lRoot = color.lightness + 0.3963377774F * color.a + 0.2158037573F * color.b;
    const float mRoot = color.lightness - 0.1055613458F * color.a - 0.0638541728F * color.b;
    const float sRoot = color.lightness - 0.0894841775F * color.a - 1.2914855480F * color.b;

    const float l = lRoot * lRoot * lRoot;
    const float m = mRoot * mRoot * mRoot;
    const float s = sRoot * sRoot * sRoot;
    const float red = 4.0767439362F * l - 3.3077115913F * m + 0.2309699292F * s;
    const float green = -1.2684380046F * l + 2.6097574011F * m - 0.3413193965F * s;
    const float blue = -0.0041960863F * l - 0.7034186147F * m + 1.7076147010F * s;

    return {
        std::clamp(color_detail::linearToSrgb(red), 0.0F, 1.0F),
        std::clamp(color_detail::linearToSrgb(green), 0.0F, 1.0F),
        std::clamp(color_detail::linearToSrgb(blue), 0.0F, 1.0F),
        std::clamp(alpha, 0.0F, 1.0F),
    };
  }

  inline OkLab interpolateOkLab(const OkLab& from, const OkLab& to, float progress) {
    return {
        .lightness = std::lerp(from.lightness, to.lightness, progress),
        .a = std::lerp(from.a, to.a, progress),
        .b = std::lerp(from.b, to.b, progress),
    };
  }

  // Premultiplied RGBA from straight-alpha base × opacity multiplier.
  inline void premultiplied(float out[4], const std::array<float, 4>& base, float opacity) {
    const float a = base[3] * opacity;
    out[0] = base[0] * a;
    out[1] = base[1] * a;
    out[2] = base[2] * a;
    out[3] = a;
  }

  // Keycap surface: a subtle lift from the panel background toward the key accent.
  inline std::array<float, 4>
  keycapBackgroundColor(const std::array<float, 4>& background, const std::array<float, 4>& accent) {
    constexpr float kLift = 0.09F;
    std::array<float, 4> result{};
    for (size_t component = 0; component < 3; ++component) {
      result[component] = std::lerp(background[component], accent[component], kLift);
    }
    result[3] = 1.0F;
    return result;
  }

  // Byte order of a packed 32-bit pixel. The X variants carry no alpha and are read as opaque.
  enum class PixelOrder : uint8_t { Argb, Abgr, Xrgb, Xbgr };

  // Mean of a rectangle of packed 32-bit pixels as Wayland stores them: premultiplied, so the sums are already
  // alpha-weighted and dividing by the alpha total gives the straight color. `stride` is the row length of the buffer
  // the rectangle is cut from, so a sub-rect is not read as one flat run. Null when nothing is left to show.
  inline std::optional<std::array<float, 4>>
  averagePixelsRect(const uint32_t* pixels, size_t stride, size_t width, size_t height, PixelOrder order) {
    if (pixels == nullptr || width == 0 || height == 0 || stride < width) {
      return std::nullopt;
    }
    const bool opaque = order == PixelOrder::Xrgb || order == PixelOrder::Xbgr;
    const bool redLow = order == PixelOrder::Abgr || order == PixelOrder::Xbgr;
    const size_t count = width * height;
    double alpha = 0.0;
    double red = 0.0;
    double green = 0.0;
    double blue = 0.0;
    for (size_t row = 0; row < height; ++row) {
      const uint32_t* line = pixels + row * stride;
      for (size_t column = 0; column < width; ++column) {
        const uint32_t pixel = line[column];
        alpha += opaque ? 1.0 : ((pixel >> 24U) & 0xFFU) / 255.0;
        red += (redLow ? (pixel & 0xFFU) : ((pixel >> 16U) & 0xFFU)) / 255.0;
        green += ((pixel >> 8U) & 0xFFU) / 255.0;
        blue += (redLow ? ((pixel >> 16U) & 0xFFU) : (pixel & 0xFFU)) / 255.0;
      }
    }
    if (alpha <= 0.0) {
      return std::nullopt;
    }
    // Straight color, clamped: malformed input that is not premultiplied could otherwise overshoot.
    const auto straight = [alpha](double sum) { return static_cast<float>(std::clamp(sum / alpha, 0.0, 1.0)); };
    return std::array<float, 4>{
        straight(red), straight(green), straight(blue), static_cast<float>(alpha / static_cast<double>(count))
    };
  }

  inline std::string rgbaHex(const std::array<float, 4>& color) {
    const auto byte = [](float component) {
      return static_cast<int>(std::lround(std::clamp(component, 0.0F, 1.0F) * 255.0F));
    };
    return std::format("#{:02X}{:02X}{:02X}{:02X}", byte(color[0]), byte(color[1]), byte(color[2]), byte(color[3]));
  }

  // Perceived brightness of an encoded color.
  inline float luminance(const std::array<float, 4>& color) {
    return color[0] * 0.2126F + color[1] * 0.7152F + color[2] * 0.0722F;
  }

  // How far apart two brightnesses must be before a title written in one stays readable on the other. Below it the
  // title vanishes into the bar, which an adaptive fill makes possible.
  constexpr float kTitleContrastThreshold = 0.35F;

  // `color` itself, or black or white when it would sit too close to `background` to read. A color with no alpha is
  // left alone: there is nothing to read, and a flipped one would carry brightness the composite cannot ignore. A
  // background with no alpha is left alone too: it is not what shows, so there is nothing to judge against.
  inline std::array<float, 4>
  contrastAdjusted(const std::array<float, 4>& color, const std::array<float, 4>& background) {
    if (color[3] <= 0.0F
        || background[3] <= 0.0F
        || std::abs(luminance(color) - luminance(background)) >= kTitleContrastThreshold) {
      return color;
    }
    const float value = luminance(background) < 0.5F ? 1.0F : 0.0F;
    return {value, value, value, color[3]};
  }

  // What the eye sees when `fill` is drawn at `fillOpacity` over `backdrop`, both straight-alpha. The palette sits
  // under every adaptive fill, and an inactive bar draws that fill dimmed over the unfocused palette, so a color
  // judged for readability must be this composite rather than the fill alone. An opaque fill at full opacity is
  // itself, and the palette drawn over itself is unchanged.
  inline std::array<float, 4>
  asShownBarColor(const std::array<float, 4>& fill, float fillOpacity, const std::array<float, 4>& backdrop) {
    // The palette drawn over itself is the palette, alpha included: the general formula would inflate the coverage.
    if (fill == backdrop) {
      return fill;
    }
    const float sourceAlpha = fill[3] * std::clamp(fillOpacity, 0.0F, 1.0F);
    const float alpha = sourceAlpha + backdrop[3] * (1.0F - sourceAlpha);
    if (alpha <= 0.0F) {
      return {0.0F, 0.0F, 0.0F, 0.0F};
    }
    std::array<float, 4> shown{};
    for (std::size_t i = 0; i < 3; ++i) {
      shown[i] = (fill[i] * sourceAlpha + backdrop[i] * backdrop[3] * (1.0F - sourceAlpha)) / alpha;
    }
    shown[3] = alpha;
    return shown;
  }

} // namespace umbriel
