// How a _NET_WM_ICON property splits into images, which image an X11 window exports, and how its straight-alpha
// pixels become premultiplied ARGB8888.
#include "check.h"
#include "xwayland/wm_icon.h"

#include <array>
#include <cstdint>
#include <vector>

namespace {

  using umbriel::largestWmIcon;
  using umbriel::parseWmIcon;
  using umbriel::WmIconImage;

} // namespace

UMBRIEL_TEST(picksTheImageWithMostPixelsRegardlessOfOrder) {
  const std::vector<uint32_t> small(16 * 16, 0xFF0000FFU);
  const std::vector<uint32_t> large(48 * 48, 0xFF00FF00U);
  const std::vector<uint32_t> medium(32 * 32, 0xFFFF0000U);
  const std::array images{
      WmIconImage{.width = 16, .height = 16, .argb = small},
      WmIconImage{.width = 48, .height = 48, .argb = large},
      WmIconImage{.width = 32, .height = 32, .argb = medium},
  };

  const auto icon = largestWmIcon(images);
  CHECK(icon.has_value());
  CHECK(icon->width == 48);
  CHECK(icon->height == 48);
  CHECK(icon->pixels.size() == 48U * 48U);
  CHECK(icon->pixels.front() == 0xFF00FF00U);
}

UMBRIEL_TEST(keepsTheFirstOfEquallySizedImages) {
  const std::vector<uint32_t> wide(4 * 2, 0xFF111111U);
  const std::vector<uint32_t> tall(2 * 4, 0xFF222222U);
  const std::array images{
      WmIconImage{.width = 4, .height = 2, .argb = wide},
      WmIconImage{.width = 2, .height = 4, .argb = tall},
  };

  const auto icon = largestWmIcon(images);
  CHECK(icon.has_value());
  CHECK(icon->width == 4);
  CHECK(icon->height == 2);
}

UMBRIEL_TEST(premultipliesStraightAlpha) {
  const std::vector<uint32_t> pixels{
      0xFF336699U, // opaque: unchanged
      0x80FF0000U, // half-transparent red
      0x80808080U, // half-transparent grey
      0x00FFFFFFU, // fully transparent: every channel cleared
  };
  const std::array images{WmIconImage{.width = 2, .height = 2, .argb = pixels}};

  const auto icon = largestWmIcon(images);
  CHECK(icon.has_value());
  CHECK(icon->pixels[0] == 0xFF336699U);
  CHECK(icon->pixels[1] == 0x80800000U);
  CHECK(icon->pixels[2] == 0x80404040U);
  CHECK(icon->pixels[3] == 0x00000000U);
}

UMBRIEL_TEST(skipsEmptyAndTruncatedImages) {
  const std::vector<uint32_t> truncated(10, 0xFFFFFFFFU);
  const std::vector<uint32_t> valid(2 * 2, 0xFF123456U);
  const std::array images{
      WmIconImage{.width = 0, .height = 8, .argb = truncated},
      WmIconImage{.width = 8, .height = 8, .argb = truncated},
      WmIconImage{.width = 2, .height = 2, .argb = valid},
  };

  const auto icon = largestWmIcon(images);
  CHECK(icon.has_value());
  CHECK(icon->width == 2);
  CHECK(icon->pixels.front() == 0xFF123456U);

  const std::array onlyBroken{WmIconImage{.width = 8, .height = 8, .argb = truncated}};
  CHECK(!largestWmIcon(onlyBroken).has_value());
  CHECK(!largestWmIcon({}).has_value());
}

UMBRIEL_TEST(parsesEveryImageOfAWellFormedProperty) {
  const std::vector<uint32_t> property{
      2, 1, 0xFF000001U, 0xFF000002U,             // 2x1
      1, 2, 0xFF000003U, 0xFF000004U,             // 1x2
      2, 2, 0xFF000005U, 0xFF000006U, 7U, 8U, 9U, // 2x2, then one stray word
  };

  const auto images = parseWmIcon(property);
  CHECK(images.size() == 3);
  CHECK(images[0].width == 2 && images[0].height == 1 && images[0].argb.front() == 0xFF000001U);
  CHECK(images[1].width == 1 && images[1].height == 2 && images[1].argb.back() == 0xFF000004U);
  CHECK(images[2].argb.size() == 4 && images[2].argb.back() == 8U);
}

UMBRIEL_TEST(stopsAtAHeaderWhosePixelCountOverflows) {
  // (0xFFFFFFFE * 0x80000001 + 2) * 4 wraps to zero in 64 bits; a parser that trusts that product never advances.
  const std::vector<uint32_t> property{0xFFFFFFFEU, 0x80000001U, 0xFF112233U, 1, 1, 0xFF445566U};

  CHECK(parseWmIcon(property).empty());
  CHECK(!largestWmIcon(parseWmIcon(property)).has_value());
}

UMBRIEL_TEST(keepsTheImagesBeforeAnUnreadableHeader) {
  const std::vector<uint32_t> property{
      1, 1, 0xFF0000FFU, // valid
      4, 4, 0xFFFFFFFFU, // claims 16 pixels, has 1
  };
  const auto images = parseWmIcon(property);
  CHECK(images.size() == 1);
  CHECK(images[0].width == 1);

  const std::vector<uint32_t> zeroWidth{0, 4, 1, 2, 3, 4};
  CHECK(parseWmIcon(zeroWidth).empty());
  const std::vector<uint32_t> headerOnly{1, 1};
  CHECK(parseWmIcon(headerOnly).empty());
  CHECK(parseWmIcon({}).empty());
}

int main() { return RUN_TESTS(); }
