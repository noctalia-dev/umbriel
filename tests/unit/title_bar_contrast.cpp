#include "scene/color.h"

#include "check.h"

#include <array>

namespace {
  constexpr std::array<float, 4> color(float red, float green, float blue, float alpha = 1.0F) {
    return {red, green, blue, alpha};
  }
} // namespace

UMBRIEL_TEST(luminanceRanksColoursByPerceivedBrightness) {
  CHECK(umbriel::luminance(color(0.0F, 0.0F, 0.0F)) < umbriel::luminance(color(0.5F, 0.5F, 0.5F)));
  CHECK(umbriel::luminance(color(0.5F, 0.5F, 0.5F)) < umbriel::luminance(color(1.0F, 1.0F, 1.0F)));
  // Green reads brighter than blue at the same intensity, which is why the weights are not equal.
  CHECK(umbriel::luminance(color(0.0F, 1.0F, 0.0F)) > umbriel::luminance(color(0.0F, 0.0F, 1.0F)));
}

UMBRIEL_TEST(contrastAdjustedKeepsAColourThatAlreadyReads) {
  // Light text on a dark bar is the ordinary case: it survives untouched, alpha included.
  const auto light = color(0.93F, 0.93F, 0.95F, 0.8F);
  CHECK(umbriel::contrastAdjusted(light, color(0.16F, 0.16F, 0.2F)) == light);
  const auto dark = color(0.1F, 0.1F, 0.12F, 1.0F);
  CHECK(umbriel::contrastAdjusted(dark, color(0.9F, 0.9F, 0.9F)) == dark);
}

UMBRIEL_TEST(contrastAdjustedReversesLowContrastText) {
  // Dark text on a dark bar flips to white, keeping its own alpha; light text on a light bar flips to black.
  CHECK(
      umbriel::contrastAdjusted(color(0.15F, 0.15F, 0.15F, 0.75F), color(0.2F, 0.2F, 0.25F))
      == color(1.0F, 1.0F, 1.0F, 0.75F)
  );
  CHECK(
      umbriel::contrastAdjusted(color(0.85F, 0.85F, 0.85F, 1.0F), color(0.8F, 0.82F, 0.8F))
      == color(0.0F, 0.0F, 0.0F, 1.0F)
  );
}

UMBRIEL_TEST(contrastAdjustedFlipsOnlyBelowTheThreshold) {
  // Just under the threshold reverses; just above it the configured color stands. The boundary itself is not pinned:
  // both sides of it are computed luminances, so no case sits exactly on it.
  const auto text = color(0.0F, 0.0F, 0.0F, 1.0F);
  const float justUnder = umbriel::kTitleContrastThreshold - 0.01F;
  const float justOver = umbriel::kTitleContrastThreshold + 0.01F;
  CHECK(umbriel::contrastAdjusted(text, color(justUnder, justUnder, justUnder)) == color(1.0F, 1.0F, 1.0F));
  CHECK(umbriel::contrastAdjusted(text, color(justOver, justOver, justOver)) == text);
}

UMBRIEL_TEST(contrastAdjustedLeavesTransparentTitleOrBackgroundAlone) {
  // Zero-alpha text is hidden; zero-alpha background is not what shows. Neither should be flipped.
  const auto hidden = color(0.1F, 0.1F, 0.1F, 0.0F);
  CHECK(umbriel::contrastAdjusted(hidden, color(0.1F, 0.1F, 0.1F)) == hidden);
  const auto text = color(0.1F, 0.1F, 0.1F, 1.0F);
  CHECK(umbriel::contrastAdjusted(text, color(0.1F, 0.1F, 0.1F, 0.0F)) == text);
}

UMBRIEL_TEST(asShownBarColorCompositesFillOverPalette) {
  // An opaque fill at full opacity is what shows; a translucent or dimmed fill blends over the backdrop; the palette
  // drawn over itself stays unchanged without inflating alpha.
  const auto fill = color(0.2F, 0.35F, 0.8F);
  CHECK(umbriel::asShownBarColor(fill, 1.0F, color(0.9F, 0.1F, 0.1F)) == fill);
  CHECK(
      umbriel::asShownBarColor(color(0.0F, 0.0F, 0.0F, 0.5F), 1.0F, color(1.0F, 1.0F, 1.0F))
      == color(0.5F, 0.5F, 0.5F, 1.0F)
  );
  CHECK(
      umbriel::asShownBarColor(color(0.25F, 0.25F, 0.25F), 0.5F, color(0.5F, 0.5F, 0.5F))
      == color(0.375F, 0.375F, 0.375F, 1.0F)
  );
  const auto palette = color(0.4F, 0.4F, 0.45F, 0.8F);
  CHECK(umbriel::asShownBarColor(palette, 0.65F, palette) == palette);
  CHECK(umbriel::asShownBarColor(palette, 1.0F, palette) == palette);
}

UMBRIEL_TEST(contrastAdjustedJudgesTheInactiveBarAsShown) {
  // The regression: the dim mask carries the title's own color, so the bar as shown sinks the title even though the
  // raw edge reads fine against it. The verdict must come from the composite.
  const auto text = color(0.5F, 0.5F, 0.5F);
  const auto edge = color(0.14F, 0.14F, 0.14F);
  const auto mask = color(0.5F, 0.5F, 0.5F);
  CHECK(umbriel::contrastAdjusted(text, edge) == text); // the raw edge reads fine: the old, wrong verdict
  const auto adjusted = umbriel::contrastAdjusted(text, umbriel::asShownBarColor(edge, 0.65F, mask));
  CHECK(adjusted == color(1.0F, 1.0F, 1.0F));
}

UMBRIEL_TEST(contrastAdjustedJudgesAPaintedButtonAtItsOpacity) {
  // A disabled button is painted at 0.35, so a black one on a white bar reads as light grey: a 0.6 grey symbol is
  // kept against the raw black and vanishes on screen. The verdict must follow the painted opacity.
  const auto glyph = color(0.6F, 0.6F, 0.6F);
  const auto button = color(0.0F, 0.0F, 0.0F);
  CHECK(umbriel::contrastAdjusted(glyph, button) == glyph); // reads on the raw color: the old, wrong verdict
  const auto adjusted =
      umbriel::contrastAdjusted(glyph, umbriel::asShownBarColor(button, 0.35F, color(1.0F, 1.0F, 1.0F)));
  CHECK(adjusted == color(0.0F, 0.0F, 0.0F));
}

int main() { return RUN_TESTS(); }
