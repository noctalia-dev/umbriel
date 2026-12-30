#include "scene/color_pick.h"

#include "scene/capture_output.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>

extern "C" {
#include <wlr/render/dmabuf.h>
}

namespace umbriel {
  void ColorPick::follow(CaptureOverlay& overlay, const CaptureOutput& output, double x, double y) {
    if (m_image != output.image) {
      m_tile.reset();
      m_pointerX = m_pointerY = -1;
      m_image = output.image;
    }
    const auto& box = output.box;
    const int nativeX = static_cast<int>((x - box.x) * m_image->width / box.width);
    const int nativeY = static_cast<int>((y - box.y) * m_image->height / box.height);
    // Apply native pointer deltas to the nudged position until the output changes.
    m_sampleX = std::clamp(m_pointerX < 0 ? nativeX : m_sampleX + nativeX - m_pointerX, 0, m_image->width - 1);
    m_sampleY = std::clamp(m_pointerY < 0 ? nativeY : m_sampleY + nativeY - m_pointerY, 0, m_image->height - 1);
    m_pointerX = nativeX;
    m_pointerY = nativeY;
    m_color = sample();
    m_magnifier.magnify(overlay, output, {.x = m_sampleX, .y = m_sampleY, .cell = m_zoom, .rgb = m_color});
  }

  void ColorPick::nudge(int dx, int dy) {
    m_sampleX = std::clamp(m_sampleX + dx, 0, m_image->width - 1);
    m_sampleY = std::clamp(m_sampleY + dy, 0, m_image->height - 1);
  }

  bool ColorPick::zoom(double delta) {
    // Accumulate smooth touchpad motion as well as discrete wheel steps.
    m_scroll += delta;
    if (std::abs(m_scroll) < 10.0) {
      return false;
    }
    m_zoom = std::clamp(m_zoom + (m_scroll < 0 ? 4 : -4), 4, 28);
    m_scroll = 0;
    return true;
  }

  // Frozen pixels never change. Read one small tile as the pointer crosses its
  // boundary, then use the same sample for the preview and the final reply.
  std::optional<uint32_t> ColorPick::sample() {
    if (!m_tile || !wlr_box_contains_point(&m_tileBox, m_sampleX, m_sampleY)) {
      const int w = std::min(m_image->width, 64);
      const int h = std::min(m_image->height, 64);
      m_tileBox = {
          std::clamp(m_sampleX - w / 2, 0, m_image->width - w), std::clamp(m_sampleY - h / 2, 0, m_image->height - h),
          w, h
      };
      wlr_dmabuf_attributes dma{};
      m_tile.reset();
      if (wlr_buffer_get_dmabuf(m_image, &dma)) {
        m_tile = readDmabuf(m_renderer, dma, m_tileBox);
      }
      if (!m_tile) {
        return std::nullopt;
      }
    }
    const auto* pixel = cairo_image_surface_get_data(m_tile.get())
        + (m_sampleY - m_tileBox.y) * cairo_image_surface_get_stride(m_tile.get())
        + (m_sampleX - m_tileBox.x) * 4;
    return (pixel[0] << 16) | (pixel[1] << 8) | pixel[2];
  }
} // namespace umbriel
