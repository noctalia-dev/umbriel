#include "scene/color_picker_overlay.h"

#include "config/config.h"
#include "core/color.h"
#include "scene/capture_output.h"
#include "scene/text_buffer.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace umbriel {
  bool ColorPickerOverlay::create(CaptureOverlay& overlay) {
    const auto& colors = config().colors;
    if (!overlay.createRects({&m_rim, 1}, colors.background, 1.0F, 0)) {
      return false;
    }
    m_zoom = wlr_scene_buffer_create(overlay.controls(), nullptr);
    m_readout = wlr_scene_buffer_create(overlay.controls(), nullptr);
    if (!m_zoom || !m_readout || !overlay.createRects(m_grid, colors.textPrimary, 0.28F, 0)) {
      return false;
    }
    wlr_scene_buffer_set_filter_mode(m_zoom, WLR_SCALE_FILTER_NEAREST);

    return overlay.createRects(m_reticle, colors.textPrimary, 1.0F, 0);
  }
  void ColorPickerOverlay::magnify(CaptureOverlay& overlay, const CaptureOutput& output, const Sample& sample) {
    const auto& [box, scale, image] = output;
    const auto& [x, y, cell, rgb] = sample;
    // Clip only the controls, not the frozen images on the other outputs.
    wlr_scene_tree_set_clip(overlay.controls(), &box);
    const int count = 2 * (75 / cell) + 1;
    const int size = count * cell;
    const int radius = size / 2;
    const int px = box.x + static_cast<int>((x + 0.5) * box.width / image->width);
    const int py = box.y + static_cast<int>((y + 0.5) * box.height / image->height);
    constexpr int border = 5;
    const int density = static_cast<int>(std::ceil(scale));
    if (rgb != m_rgb || !m_readout->buffer || m_density != density) {
      const auto r = rgb.value_or(0) >> 16;
      const auto g = (rgb.value_or(0) >> 8) & 255U;
      const auto b = rgb.value_or(0) & 255U;
      const float color[]{r / 255.0F, g / 255.0F, b / 255.0F, 1.0F};
      const float luminance = 0.2126F * color_detail::srgbToLinear(color[0])
          + 0.7152F * color_detail::srgbToLinear(color[1])
          + 0.0722F * color_detail::srgbToLinear(color[2]);
      const float ink = luminance > 0.179F ? 0.0F : 1.0F;
      const float contrast[]{ink, ink, ink, 1.0F};
      wlr_scene_rect_set_color(m_rim, color);
      for (auto* edge : m_reticle) {
        wlr_scene_rect_set_color(edge, contrast);
      }
      auto label = renderTextBuffer(
          {.markup = rgb
               ? std::format(
                     "<span foreground='{}'>#{:06X}  <span size='small' alpha='75%'>{:3} {:3} {:3}</span></span>",
                     ink == 0 ? "#000000" : "#ffffff", *rgb, r, g, b
                 )
               : "<span foreground='#ffffff'>Unavailable</span>",
           .font = "Monospace Bold 10",
           .padding = 9,
           .scale = static_cast<double>(density),
           .bgR = color[0],
           .bgG = color[1],
           .bgB = color[2],
           .bgA = 1.0}
      );
      wlr_scene_buffer_set_buffer(m_readout, label.buffer);
      if (label.buffer) {
        wlr_buffer_drop(label.buffer);
        wlr_scene_buffer_set_dest_size(m_readout, label.logicalWidth, label.logicalHeight);
        wlr_scene_buffer_set_corner_radius(m_readout, label.logicalHeight / 2);
      }
      m_rgb = rgb;
      m_density = density;
    }
    const int ox = px - radius;
    const int oy = py - radius;
    const int outer = radius + border;
    CaptureOverlay::place(m_rim, px - outer, py - outer, 2 * outer, 2 * outer);
    wlr_scene_rect_set_corner_radius(m_rim, outer);
    wlr_scene_buffer_set_corner_radius(m_zoom, radius);
    for (size_t i = 0; i < m_grid.size(); i += 2) {
      const int offset = (static_cast<int>(i / 2) + 1) * cell;
      const int d = offset - radius;
      const int half = cell >= 12 && offset < size ? static_cast<int>(std::sqrt(radius * radius - d * d)) : 0;
      CaptureOverlay::place(m_grid[i], ox + offset, py - half, 1, 2 * half);
      CaptureOverlay::place(m_grid[i + 1], px - half, oy + offset, 2 * half, 1);
    }
    // Crop the texels, not the circle: the sampled cell stays centered at output edges.
    const int sx = x - count / 2;
    const int sy = y - count / 2;
    const int dx = std::max(0, -sx) * cell;
    const int dy = std::max(0, -sy) * cell;
    const int cols = std::min(image->width, sx + count) - std::max(0, sx);
    const int rows = std::min(image->height, sy + count) - std::max(0, sy);
    const wlr_fbox source{
        static_cast<double>(std::max(0, sx)), static_cast<double>(std::max(0, sy)), static_cast<double>(cols),
        static_cast<double>(rows)
    };
    const wlr_box circle{-dx, -dy, size, size};
    if (m_zoom->buffer != image) {
      wlr_scene_buffer_set_buffer(m_zoom, image);
    }
    wlr_scene_buffer_set_source_box(m_zoom, &source);
    wlr_scene_buffer_set_dest_size(m_zoom, cols * cell, rows * cell);
    wlr_scene_buffer_set_corner_box(m_zoom, &circle);
    wlr_scene_node_set_position(&m_zoom->node, ox + dx, oy + dy);
    const int cx = px - cell / 2;
    const int cy = py - cell / 2;
    CaptureOverlay::place(m_reticle[0], cx - 2, cy - 2, cell + 4, 2);
    CaptureOverlay::place(m_reticle[1], cx - 2, cy + cell, cell + 4, 2);
    CaptureOverlay::place(m_reticle[2], cx - 2, cy, 2, cell);
    CaptureOverlay::place(m_reticle[3], cx + cell, cy, 2, cell);
    const int width = m_readout->dst_width;
    const int height = m_readout->dst_height;
    const int left = std::clamp(px - width / 2, box.x, box.x + std::max(0, box.width - width));
    const int below = py + outer + 4;
    const int above = py - outer - 4 - height;
    const int last = box.y + std::max(0, box.height - height);
    const bool flip = below > last && (above >= box.y || py >= box.y + box.height / 2);
    const int top = std::clamp(flip ? above : below, box.y, last);
    wlr_scene_node_set_position(&m_readout->node, left, top);
    const int x0 = std::min(px - outer, left);
    const int y0 = std::min(py - outer, top);
    overlay.hint(
        box, scale, "Click to pick color     Scroll  Zoom     Arrows  Move     Esc  Cancel",
        {x0, y0, std::max(px + outer, left + width) - x0, std::max(py + outer, top + height) - y0},
        CaptureOverlay::HintPlacement::Picker
    );
  }

} // namespace umbriel
