#pragma once

#include <array>
#include <cstdint>
#include <drm_fourcc.h>
#include <optional>
#include <utility>

namespace umbriel {

  template <typename Probe> std::optional<uint32_t> selectSdr10RenderFormat(uint32_t currentFormat, Probe&& accepts) {
    std::array candidates{DRM_FORMAT_XRGB2101010, DRM_FORMAT_XBGR2101010};
    if (currentFormat == DRM_FORMAT_XBGR2101010) {
      std::swap(candidates[0], candidates[1]);
    }
    for (const uint32_t candidate : candidates) {
      if (accepts(candidate)) {
        return candidate;
      }
    }
    return std::nullopt;
  }

  // XRGB8888 unless the output shares no XRGB8888 layout with the renderer but
  // shares an ARGB8888 one (a secondary-GPU output the renderer reaches through
  // readback).
  template <typename Shares> uint32_t selectSdr8RenderFormat(Shares&& sharesLayout) {
    if (sharesLayout(DRM_FORMAT_XRGB8888) || !sharesLayout(DRM_FORMAT_ARGB8888)) {
      return DRM_FORMAT_XRGB8888;
    }
    return DRM_FORMAT_ARGB8888;
  }

  inline bool deriveTenBitSdrActive(bool enabled, bool hdrActive, uint32_t renderFormat) {
    return enabled && !hdrActive && (renderFormat == DRM_FORMAT_XRGB2101010 || renderFormat == DRM_FORMAT_XBGR2101010);
  }

} // namespace umbriel
