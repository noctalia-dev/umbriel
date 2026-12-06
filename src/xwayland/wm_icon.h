#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace umbriel {

  // One image of an X11 window's _NET_WM_ICON: width * height straight-alpha 0xAARRGGBB values, row by row.
  struct WmIconImage {
    uint32_t width = 0;
    uint32_t height = 0;
    std::span<const uint32_t> argb;
  };

  // A window icon as DRM_FORMAT_ARGB8888 with premultiplied alpha, the layout wl_shm icon buffers use.
  struct WmIcon {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint32_t> pixels;

    bool operator==(const WmIcon&) const = default;
  };

  // The images of a _NET_WM_ICON property, each pointing into `property`. Reading stops at the first header with a
  // zero dimension or more pixels than the property has left, since nothing after it can be located.
  std::vector<WmIconImage> parseWmIcon(std::span<const uint32_t> property);

  // The image with the most pixels, premultiplied. Images that are empty or shorter than width * height are skipped.
  std::optional<WmIcon> largestWmIcon(std::span<const WmIconImage> images);

} // namespace umbriel
