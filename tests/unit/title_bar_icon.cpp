#include "scene/title_bar_icon.h"

#include "check.h"

extern "C" {
#include <wlr/types/wlr_buffer.h>
}

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <drm_fourcc.h>

namespace {
  struct Pixels {
    wlr_buffer* buffer;
    void* data = nullptr;
    uint32_t format = 0;
    size_t stride = 0;
    bool accessible = false;

    Pixels(umbriel::TitleBarButton button, int size, const umbriel::TitleBarGlyph& glyph = {})
        : buffer(umbriel::renderTitleBarIcon(button, size, {1.0F, 1.0F, 1.0F, 1.0F}, glyph)) {
      accessible = wlr_buffer_begin_data_ptr_access(buffer, WLR_BUFFER_DATA_PTR_ACCESS_READ, &data, &format, &stride);
      CHECK(accessible);
      CHECK_EQ(format, DRM_FORMAT_ARGB8888);
      CHECK_EQ(buffer->width, size);
      CHECK_EQ(buffer->height, size);
    }

    ~Pixels() {
      if (accessible) {
        wlr_buffer_end_data_ptr_access(buffer);
      }
      wlr_buffer_drop(buffer);
    }

    uint32_t at(int x, int y) const {
      const auto* row = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(data) + y * stride);
      return row[x];
    }
    uint32_t alpha(int x, int y) const { return at(x, y) >> 24; }
  };
} // namespace

UMBRIEL_TEST(buttonSymbolsHaveDistinctGeometry) {
  using umbriel::TitleBarButton;
  for (const int size : {8, 14, 18, 28, 64}) {
    const Pixels close(TitleBarButton::Close, size);
    const Pixels maximize(TitleBarButton::Maximize, size);
    const Pixels minimize(TitleBarButton::Minimize, size);
    if (!close.accessible || !maximize.accessible || !minimize.accessible) {
      return;
    }
    CHECK(close.alpha(size / 2, size / 2) > 0);
    CHECK_EQ(maximize.alpha(size / 2, size / 2), 0U);
    CHECK_EQ(minimize.alpha(size / 2, size / 2), 0U);
    CHECK(maximize.alpha(size / 2, size / 4) > 0);
    CHECK(minimize.alpha(size / 2, size * 7 / 10) > 0);
    CHECK_EQ(minimize.alpha(size / 2, size / 4), 0U);
  }
}

UMBRIEL_TEST(buttonSymbolsKeepTransparentAntialiasedEdges) {
  using umbriel::TitleBarButton;
  for (const auto button : {TitleBarButton::Close, TitleBarButton::Maximize, TitleBarButton::Minimize}) {
    const Pixels image(button, 28);
    if (!image.accessible) {
      return;
    }
    int ink = 0;
    int antialiased = 0;
    for (int y = 0; y < 28; ++y) {
      for (int x = 0; x < 28; ++x) {
        const uint32_t pixel = image.at(x, y);
        const uint32_t alpha = pixel >> 24;
        CHECK_EQ((pixel >> 16) & 255U, alpha);
        CHECK_EQ((pixel >> 8) & 255U, alpha);
        CHECK_EQ(pixel & 255U, alpha);
        ink += alpha > 0;
        antialiased += alpha > 0 && alpha < 255;
      }
    }
    CHECK(ink > 0 && ink < 28 * 28 / 2);
    CHECK(antialiased > 0);
    CHECK_EQ(image.alpha(0, 0), 0U);
    CHECK_EQ(image.alpha(27, 27), 0U);
  }
}

UMBRIEL_TEST(glyphSettingsDeriveFromTheButtonUntilSet) {
  CHECK(umbriel::titleBarGlyph(24, -1, -1.0) == umbriel::TitleBarGlyph{});
  const umbriel::TitleBarGlyph set = umbriel::titleBarGlyph(24, 8, 2.0);
  CHECK_EQ(set.size, 8.0 / 24.0);
  CHECK_EQ(set.stroke, 2.0 / 24.0);
  // A symbol never outgrows its button.
  CHECK_EQ(umbriel::titleBarGlyph(14, 20, -1.0).size, 1.0);
}

UMBRIEL_TEST(glyphSizeAndWidthShapeTheSymbol) {
  using umbriel::TitleBarButton;
  const auto inkExtent = [](const Pixels& image, int size) {
    int first = size;
    int last = -1;
    for (int x = 0; x < size; ++x) {
      if (image.alpha(x, x) > 127) {
        first = std::min(first, x);
        last = std::max(last, x);
      }
    }
    return last - first + 1;
  };
  const auto ink = [](const Pixels& image, int size) {
    int count = 0;
    for (int y = 0; y < size; ++y) {
      for (int x = 0; x < size; ++x) {
        count += image.alpha(x, y) > 0;
      }
    }
    return count;
  };
  const Pixels standard(TitleBarButton::Close, 48);
  const Pixels small(TitleBarButton::Close, 48, {.size = 0.25});
  const Pixels thick(TitleBarButton::Close, 48, {.stroke = 0.25});
  if (!standard.accessible || !small.accessible || !thick.accessible) {
    return;
  }
  // The X's diagonal spans the configured fraction of the button, plus its round caps.
  CHECK(inkExtent(small, 48) < inkExtent(standard, 48));
  CHECK(inkExtent(small, 48) <= 12 + 4);
  CHECK(inkExtent(standard, 48) >= 24);
  CHECK(ink(thick, 48) > ink(standard, 48) * 2);
  CHECK(small.alpha(24, 24) > 0);
  CHECK_EQ(small.alpha(14, 14), 0U);
}

UMBRIEL_TEST(appIconPreservesAspectAndAlphaAndRejectsInvalidPixels) {
  std::array<uint32_t, 2> row{0x80800000U, 0x80800000U};
  CHECK(umbriel::renderAppIcon(row.data(), 2, 1, 4, DRM_FORMAT_ARGB8888, 16) == nullptr);
  CHECK(umbriel::renderAppIcon(row.data(), 2, 1, 8, DRM_FORMAT_INVALID, 16) == nullptr);
  for (const auto format : {DRM_FORMAT_ARGB8888, DRM_FORMAT_XRGB8888}) {
    auto* icon = umbriel::renderAppIcon(row.data(), 2, 1, 8, format, 16);
    CHECK(icon != nullptr);
    void* pixels = nullptr;
    size_t stride = 0;
    uint32_t outputFormat = 0;
    CHECK(wlr_buffer_begin_data_ptr_access(icon, WLR_BUFFER_DATA_PTR_ACCESS_READ, &pixels, &outputFormat, &stride));
    const auto* data = static_cast<const uint32_t*>(pixels);
    CHECK_EQ(data[0], 0U);
    CHECK_EQ(data[8 * stride / sizeof(uint32_t) + 8], format == DRM_FORMAT_ARGB8888 ? 0x80800000U : 0xFF800000U);
    wlr_buffer_end_data_ptr_access(icon);
    wlr_buffer_drop(icon);
  }
}

int main() { return RUN_TESTS(); }
