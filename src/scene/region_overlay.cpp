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

  bool RegionOverlay::create(wlr_scene_tree* parent) {
    m_tree = wlr_scene_tree_create(parent);
    if (!m_tree || !umbrielfx_scene_node_set_capture_excluded(&m_tree->node, true)) {
      return false;
    }
    m_images = wlr_scene_tree_create(m_tree);
    if (!m_images) {
      return false;
    }
    const auto& colors = config().colors;
    auto createRects = [this](auto& rects, const auto& color, float opacity, int radius) {
      float rgba[4]{};
      premultiplied(rgba, color, opacity);
      for (auto& rect : rects) {
        rect = wlr_scene_rect_create(m_tree, 1, 1, rgba);
        if (!rect) {
          return false;
        }
        wlr_scene_rect_set_corner_radius(rect, radius);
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
    m_panel = wlr_scene_rect_create(m_tree, 1, 1, bg);
    m_label = wlr_scene_buffer_create(m_tree, nullptr);
    if (!m_panel || !m_label) {
      return false;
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

  void RegionOverlay::update(
      const wlr_box& bounds, const wlr_box& selection, const wlr_box& output, double scale, bool confirm, int width,
      int height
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
        const int size = selected && (row != 1 || h > 32) && (col != 1 || w > 32) ? 10 : 0;
        place(m_handles[i++], x + col * w / 2 - size / 2, y + row * h / 2 - size / 2, size, size);
      }
    }
    const auto text = selected
        ? std::format(
              "{} × {} px     {}     Esc  Cancel", width, height, confirm ? "Enter  Capture" : "Release to capture"
          )
        : "Drag to select     Ctrl+A  Select all     Esc  Cancel";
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
    const int top = selected && bottom > output.y + output.height - m_height - 42 && y > output.y + m_height + 42
        ? output.y + 22
        : output.y + output.height - m_height - 22;
    place(m_panel, left, top, m_width, m_height);
    wlr_scene_node_set_position(&m_label->node, left, top);
  }
} // namespace umbriel
