#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace umbriel {

  // One image of an X11 window's _NET_WM_ICON: width * height straight-alpha 0xAARRGGBB values, row by row.
  struct WmIconImage {
    uint32_t width = 0;
    uint32_t height = 0;
    std::span<const uint32_t> argb;
  };

  // The pixel size of the image a window's icon is exported at.
  struct WmIconSize {
    uint32_t width = 0;
    uint32_t height = 0;

    bool operator==(const WmIconSize&) const = default;
  };

  // The images of a _NET_WM_ICON property, each pointing into `property`. Reading stops at the first header with a
  // zero dimension or more pixels than the property has left, since nothing after it can be located.
  std::vector<WmIconImage> parseWmIcon(std::span<const uint32_t> property);

  // The image with the most pixels, or null. Images that are empty or shorter than width * height are skipped.
  const WmIconImage* largestWmIconImage(std::span<const WmIconImage> images);

  // Writes `argb`'s straight-alpha pixels into `out` premultiplied, as DRM_FORMAT_ARGB8888 like wl_shm icon buffers.
  // `out` holds at least as many pixels as `argb`.
  void premultiplyWmIcon(std::span<const uint32_t> argb, std::span<uint32_t> out);

} // namespace umbriel
