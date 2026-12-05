#include "xwayland/wm_icon.h"

#include <algorithm>
#include <iterator>

namespace umbriel {

  namespace {

    uint32_t premultiply(uint32_t argb) {
      const uint32_t alpha = argb >> 24U;
      if (alpha == 0xFFU) {
        return argb;
      }
      if (alpha == 0U) {
        return 0U;
      }
      const auto scale = [alpha](uint32_t channel) { return ((channel & 0xFFU) * alpha + 127U) / 255U; };
      return (alpha << 24U) | (scale(argb >> 16U) << 16U) | (scale(argb >> 8U) << 8U) | scale(argb);
    }

  } // namespace

  std::optional<WmIcon> largestWmIcon(std::span<const WmIconImage> images) {
    const WmIconImage* best = nullptr;
    uint64_t bestPixels = 0;
    for (const WmIconImage& image : images) {
      const uint64_t pixels = static_cast<uint64_t>(image.width) * image.height;
      if (pixels == 0 || image.argb.size() < pixels || pixels <= bestPixels) {
        continue;
      }
      best = &image;
      bestPixels = pixels;
    }
    if (best == nullptr) {
      return std::nullopt;
    }
    WmIcon icon{.width = best->width, .height = best->height, .pixels = {}};
    icon.pixels.reserve(bestPixels);
    std::ranges::transform(best->argb.first(bestPixels), std::back_inserter(icon.pixels), premultiply);
    return icon;
  }

} // namespace umbriel
