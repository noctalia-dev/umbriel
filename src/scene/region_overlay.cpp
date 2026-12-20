#include "scene/region_overlay.h"

#include "config/config.h"
#include "scene/color.h"
#include "scene/text_buffer.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace umbriel {
  namespace {
    void place(wlr_scene_rect* rect, int x, int y, int width, int height) {
      const bool visible = width > 0 && height > 0;
      wlr_scene_node_set_enabled(&rect->node, visible);
      if (visible) {
        wlr_scene_rect_set_size(rect, width, height);
        wlr_scene_node_set_position(&rect->node, x, y);
      }
    }
  } // namespace

  RegionOverlay::~RegionOverlay() {
    if (m_tree) {
      wlr_scene_node_destroy(&m_tree->node);
    }
  }

  void RegionOverlay::hide() { wlr_scene_node_set_enabled(&m_tree->node, false); }

  bool RegionOverlay::create(wlr_scene_tree* parent, bool picker) {
    m_tree = wlr_scene_tree_create(parent);
    if (!m_tree || !umbrielfx_scene_node_set_capture_excluded(&m_tree->node, true)) {
      return false;
    }
    m_images = wlr_scene_tree_create(m_tree);
    m_controls = wlr_scene_tree_create(m_tree);
    if (!m_images || !m_controls) {
      return false;
    }
    const auto& colors = config().colors;
    auto createRects = [this](auto& rects, const auto& color, float opacity, int radius) {
      float rgba[4]{};
      premultiplied(rgba, color, opacity);
      for (auto& rect : rects) {
        rect = wlr_scene_rect_create(m_controls, 1, 1, rgba);
        if (!rect) {
          return false;
        }
        wlr_scene_rect_set_corner_radius(rect, radius);
        wlr_scene_node_set_enabled(&rect->node, false);
      }
      return true;
    };
    if (!createRects(m_shade, colors.background, 0.52F, 0)
        || !createRects(m_edges, colors.accentPrimary, 1.0F, 0)
        || !createRects(m_handles, colors.accentPrimary, 1.0F, 4)) {
      return false;
    }
    float bg[4]{};
    premultiplied(bg, colors.background, 0.96F);
    m_panel = wlr_scene_rect_create(m_controls, 1, 1, bg);
    m_label = wlr_scene_buffer_create(m_controls, nullptr);
    if (!m_panel || !m_label) {
      return false;
    }
    if (picker) {
      m_zoom = wlr_scene_buffer_create(m_controls, nullptr);
      m_readout = wlr_scene_buffer_create(m_controls, nullptr);
      if (!m_zoom || !m_readout || !createRects(m_grid, colors.textPrimary, 0.28F, 0)) {
        return false;
      }
      wlr_scene_buffer_set_filter_mode(m_zoom, WLR_SCALE_FILTER_NEAREST);
    }
    for (auto* edge : m_edges) {
      wlr_scene_node_raise_to_top(&edge->node);
    }
    wlr_scene_rect_set_corner_radius(m_panel, std::min(config().appearance.cornerRadius, 14));
    return true;
  }

  bool RegionOverlay::addOutput(wlr_buffer* image, const wlr_box& box) {
    auto* node = wlr_scene_buffer_create(m_images, image);
    if (!node) {
      return false;
    }
    wlr_scene_buffer_set_dest_size(node, box.width, box.height);
    wlr_scene_node_set_position(&node->node, box.x, box.y);
    return true;
  }

  void RegionOverlay::magnify(
      wlr_buffer* image, const wlr_box& output, double scale, int x, int y, int cell, std::optional<uint32_t> rgb
  ) {
    // Clip only the controls, not the frozen images on the other outputs.
    wlr_scene_tree_set_clip(m_controls, &output);
    const int count = 2 * (75 / cell) + 1;
    const int size = count * cell;
    const int radius = size / 2;
    const int px = output.x + static_cast<int>((x + 0.5) * output.width / image->width);
    const int py = output.y + static_cast<int>((y + 0.5) * output.height / image->height);
    constexpr int border = 5;
    const int density = static_cast<int>(std::ceil(scale));
    if (rgb != m_rgb || !m_readout->buffer || m_scale != density) {
      const auto r = rgb.value_or(0) >> 16;
      const auto g = (rgb.value_or(0) >> 8) & 255U;
      const auto b = rgb.value_or(0) & 255U;
      const float color[]{r / 255.0F, g / 255.0F, b / 255.0F, 1.0F};
      const float luminance = 0.2126F * color_detail::srgbToLinear(color[0])
          + 0.7152F * color_detail::srgbToLinear(color[1])
          + 0.0722F * color_detail::srgbToLinear(color[2]);
      const float ink = luminance > 0.179F ? 0.0F : 1.0F;
      const float contrast[]{ink, ink, ink, 1.0F};
      wlr_scene_rect_set_color(m_shade[0], color);
      for (auto* edge : m_edges) {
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
    }
    const int ox = px - radius;
    const int oy = py - radius;
    const int outer = radius + border;
    place(m_shade[0], px - outer, py - outer, 2 * outer, 2 * outer);
    wlr_scene_rect_set_corner_radius(m_shade[0], outer);
    wlr_scene_buffer_set_corner_radius(m_zoom, radius);
    for (size_t i = 0; i < m_grid.size(); i += 2) {
      const int offset = (static_cast<int>(i / 2) + 1) * cell;
      const int d = offset - radius;
      const int half = cell >= 12 && offset < size ? static_cast<int>(std::sqrt(radius * radius - d * d)) : 0;
      place(m_grid[i], ox + offset, py - half, 1, 2 * half);
      place(m_grid[i + 1], px - half, oy + offset, 2 * half, 1);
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
    place(m_edges[0], cx - 2, cy - 2, cell + 4, 2);
    place(m_edges[1], cx - 2, cy + cell, cell + 4, 2);
    place(m_edges[2], cx - 2, cy, 2, cell);
    place(m_edges[3], cx + cell, cy, 2, cell);
    const int width = m_readout->dst_width;
    const int height = m_readout->dst_height;
    const int left = std::clamp(px - width / 2, output.x, output.x + std::max(0, output.width - width));
    const int below = py + outer + 4;
    const int above = py - outer - 4 - height;
    const int last = output.y + std::max(0, output.height - height);
    const bool flip = below > last && (above >= output.y || py >= output.y + output.height / 2);
    const int top = std::clamp(flip ? above : below, output.y, last);
    wlr_scene_node_set_position(&m_readout->node, left, top);
    const int x0 = std::min(px - outer, left);
    const int y0 = std::min(py - outer, top);
    hint(
        output, scale, "Click to pick color     Scroll  Zoom     Arrows  Move     Esc  Cancel",
        {x0, y0, std::max(px + outer, left + width) - x0, std::max(py + outer, top + height) - y0}
    );
  }

  void RegionOverlay::update(
      const wlr_box& bounds, const wlr_box& selection, const wlr_box& output, double scale, bool confirm, int width,
      int height, bool pickOutput, bool delegated
  ) {
    const auto [x, y, w, h] = selection;
    const bool selected = w > 0 && h > 0;
    const int right = x + w;
    const int bottom = y + h;
    const int line = selected ? 2 : 0;
    place(m_shade[0], bounds.x, bounds.y, bounds.width, selected ? y - bounds.y : bounds.height);
    place(m_shade[1], bounds.x, bottom, bounds.width, selected ? bounds.y + bounds.height - bottom : 0);
    place(m_shade[2], bounds.x, y, x - bounds.x, selected ? h : 0);
    place(m_shade[3], right, y, bounds.x + bounds.width - right, selected ? h : 0);
    place(m_edges[0], x, y - line, w, line);
    place(m_edges[1], x, bottom, w, line);
    place(m_edges[2], x - line, y - line, line, h + 2 * line);
    place(m_edges[3], right, y - line, line, h + 2 * line);
    size_t i = 0;
    for (int row = 0; row < 3; ++row) {
      for (int col = 0; col < 3; ++col) {
        if (row == 1 && col == 1) {
          continue;
        }
        const int size = !pickOutput && selected && (row != 1 || h > 32) && (col != 1 || w > 32) ? 10 : 0;
        place(m_handles[i++], x + col * w / 2 - size / 2, y + row * h / 2 - size / 2, size, size);
      }
    }
    const auto& settings = config().screenshot;
    std::string text;
    if (pickOutput) {
      text = "Click to capture display     Esc  Cancel";
    } else {
      if (selected && settings.showRegionDimensions) {
        text = std::format("{} × {} px", width, height);
      }
      if (settings.showRegionHint) {
        if (!text.empty()) {
          text += "     ";
        }
        if (!selected) {
          text += "Drag to select     Ctrl+A  Select all";
        } else if (confirm) {
          text += "Enter  Capture";
          if (delegated) {
            text += "     Ctrl+C  Copy     Ctrl+S  Save";
          }
        } else {
          text += "Release to capture";
        }
        text += "     Esc  Cancel";
      }
    }
    hint(output, scale, text, selection);
  }

  void RegionOverlay::hint(const wlr_box& output, double scale, const std::string& text, const wlr_box& avoid) {
    wlr_scene_node_set_enabled(&m_label->node, !text.empty());
    if (text.empty()) {
      wlr_scene_node_set_enabled(&m_panel->node, false);
      return;
    }
    const double density = std::ceil(scale);
    if (m_text != text || m_scale != density || m_width > output.width) {
      const auto& colors = config().colors;
      auto rendered = renderTextBuffer(
          {.markup = std::format("<span foreground='{}'>{}</span>", rgbaHex(colors.textPrimary), text),
           .font = "Sans Bold 10",
           .maxWidth = std::max(1, output.width - 48),
           .padding = 10,
           .scale = density}
      );
      if (!rendered.buffer) {
        return;
      }
      m_width = rendered.logicalWidth;
      m_height = rendered.logicalHeight;
      m_text = text;
      m_scale = density;
      wlr_scene_buffer_set_buffer(m_label, rendered.buffer);
      wlr_buffer_drop(rendered.buffer);
      wlr_scene_buffer_set_dest_size(m_label, m_width, m_height);
    }
    const int left = output.x + (output.width - m_width) / 2;
    const bool hitsBottom = avoid.y + avoid.height > output.y + output.height - m_height - 42;
    const bool hitsTop = avoid.y <= output.y + m_height + 42;
    if (!m_zoom) {
      m_hintAtTop = hitsBottom && !hitsTop;
    } else if (avoid.x + avoid.width > left - 20 && avoid.x < left + m_width + 20 && hitsTop != hitsBottom) {
      m_hintAtTop = hitsBottom;
    }
    const int top = m_hintAtTop ? output.y + 22 : output.y + output.height - m_height - 22;
    place(m_panel, left, top, m_width, m_height);
    wlr_scene_node_set_position(&m_label->node, left, top);
  }
} // namespace umbriel
