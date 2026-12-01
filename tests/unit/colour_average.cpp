#include "check.h"
#include "scene/color.h"

#include <array>
#include <cstdint>

using umbriel::averagePixelsRect;
using umbriel::PixelOrder;

namespace {
  constexpr uint32_t argb(uint32_t red, uint32_t green, uint32_t blue, uint32_t alpha) {
    return (alpha << 24U) | (red << 16U) | (green << 8U) | blue;
  }

  std::optional<std::array<float, 4>> averageStrip(const uint32_t* pixels, size_t count, PixelOrder order) {
    return averagePixelsRect(pixels, count, count, 1, order);
  }

  void checkColor(
      const std::optional<std::array<float, 4>>& got, double red, double green, double blue, double alpha,
      double tol = 0.002
  ) {
    CHECK(got.has_value());
    CHECK_NEAR((*got)[0], red, tol);
    CHECK_NEAR((*got)[1], green, tol);
    CHECK_NEAR((*got)[2], blue, tol);
    CHECK_NEAR((*got)[3], alpha, tol);
  }
} // namespace

UMBRIEL_TEST(averagePixelsIsTheMeanOfAnOpaqueStrip) {
  // A green edge over a red body averages to the midpoint of the two colours it covers.
  const std::array<uint32_t, 4> strip{
      argb(255, 0, 0, 255), argb(255, 0, 0, 255), argb(0, 255, 0, 255), argb(0, 255, 0, 255)
  };
  checkColor(averageStrip(strip.data(), strip.size(), PixelOrder::Argb), 0.5, 0.5, 0.0, 1.0);
}

UMBRIEL_TEST(averagePixelsReadsPremultipliedPixelsOnce) {
  // Premultiplied half-transparent red is (128, 0, 0, 128) and is still red; a second alpha weighting would halve it.
  const std::array<uint32_t, 2> strip{argb(128, 0, 0, 128), argb(128, 0, 0, 128)};
  checkColor(averageStrip(strip.data(), strip.size(), PixelOrder::Argb), 1.0, 0.0, 0.0, 128.0 / 255.0, 0.004);
}

UMBRIEL_TEST(averagePixelsIgnoresTransparentPixels) {
  // A cleared (premultiplied zero) pixel adds no hue, only its alpha.
  const std::array<uint32_t, 3> strip{argb(0, 0, 0, 0), argb(0, 255, 0, 255), argb(0, 255, 0, 255)};
  checkColor(averageStrip(strip.data(), strip.size(), PixelOrder::Argb), 0.0, 1.0, 0.0, 2.0 / 3.0);
}

UMBRIEL_TEST(averagePixelsFollowsTheReadOrder) {
  // The renderer may hand back ABGR; the X variants carry no alpha.
  // In ABGR the red byte sits lowest, so opaque red packs as 0xFF0000FF.
  const std::array<uint32_t, 1> abgr{0xFF0000FFU};
  checkColor(averageStrip(abgr.data(), abgr.size(), PixelOrder::Abgr), 1.0, 0.0, 0.0, 1.0);
  const std::array<uint32_t, 1> xrgb{argb(0, 0, 255, 0)};
  checkColor(averageStrip(xrgb.data(), xrgb.size(), PixelOrder::Xrgb), 0.0, 0.0, 1.0, 1.0);
}

UMBRIEL_TEST(averagePixelsHasNothingToShowForAFullyTransparentStrip) {
  const std::array<uint32_t, 2> strip{argb(0, 0, 0, 0), argb(0, 0, 0, 0)};
  CHECK(!averageStrip(strip.data(), strip.size(), PixelOrder::Argb).has_value());
  CHECK(!averageStrip(nullptr, 4, PixelOrder::Argb).has_value());
  CHECK(!averageStrip(strip.data(), 0, PixelOrder::Argb).has_value());
}

UMBRIEL_TEST(averagePixelsRectAveragesEachRegionOnItsOwnRows) {
  // Two rows of four: the left half red, the right half green. A strided read must not run the rows together, and the
  // two regions are what a mirrored bar's title and button row are read as.
  const std::array<uint32_t, 8> pixels{
      argb(255, 0, 0, 255), argb(255, 0, 0, 255), argb(0, 255, 0, 255), argb(0, 255, 0, 255),
      argb(255, 0, 0, 255), argb(255, 0, 0, 255), argb(0, 255, 0, 255), argb(0, 255, 0, 255),
  };
  checkColor(averagePixelsRect(pixels.data(), 4, 2, 2, PixelOrder::Argb), 1.0, 0.0, 0.0, 1.0);
  checkColor(averagePixelsRect(pixels.data() + 2, 4, 2, 2, PixelOrder::Argb), 0.0, 1.0, 0.0, 1.0);
}

UMBRIEL_TEST(averagePixelsRectHasNothingToShowForAnEmptyRegion) {
  const std::array<uint32_t, 2> row{argb(255, 0, 0, 255), argb(0, 0, 0, 0)};
  CHECK(!averagePixelsRect(row.data(), 2, 0, 2, PixelOrder::Argb).has_value());
  CHECK(!averagePixelsRect(row.data(), 2, 2, 0, PixelOrder::Argb).has_value());
  // A stride narrower than the region would read the next row's pixels as this one's.
  CHECK(!averagePixelsRect(row.data(), 1, 2, 1, PixelOrder::Argb).has_value());
  const std::array<uint32_t, 1> clear{argb(0, 0, 0, 0)};
  CHECK(!averagePixelsRect(clear.data(), 1, 1, 1, PixelOrder::Argb).has_value());
}

int main() { return RUN_TESTS(); }
