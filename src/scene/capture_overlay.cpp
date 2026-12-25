#include "scene/capture_overlay.h"

#include "config/config.h"
#include "scene/color.h"
#include "scene/text_buffer.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace umbriel {
  void CaptureOverlay::place(wlr_scene_rect* rect, int x, int y, int width, int height) {
    const bool visible = width > 0 && height > 0;
    wlr_scene_node_set_enabled(&rect->node, visible);
    if (visible) {
      wlr_scene_rect_set_size(rect, width, height);
      wlr_scene_node_set_position(&rect->node, x, y);
    }
  }
  CaptureOverlay::~CaptureOverlay() {
    if (m_tree) {
      wlr_scene_node_destroy(&m_tree->node);
    }
  }

  void CaptureOverlay::setVisible(bool visible) { wlr_scene_node_set_enabled(&m_tree->node, visible); }

  bool CaptureOverlay::create(wlr_scene_tree* parent) {
    m_tree = wlr_scene_tree_create(parent);
    if (!m_tree || !umbrielfx_scene_node_set_capture_excluded(&m_tree->node, true)) {
      return false;
    }
    m_images = wlr_scene_tree_create(m_tree);
    m_controls = wlr_scene_tree_create(m_tree);
    if (!m_images || !m_controls) {
      return false;
    }
    float bg[4]{};
    premultiplied(bg, config().colors.background, 0.96F);
    m_panel = wlr_scene_rect_create(m_controls, 1, 1, bg);
    m_label = wlr_scene_buffer_create(m_controls, nullptr);
    if (!m_panel || !m_label) {
      return false;
    }
    wlr_scene_rect_set_corner_radius(m_panel, std::min(config().appearance.cornerRadius, 14));
    return true;
  }

  bool CaptureOverlay::addOutput(wlr_buffer* image, const wlr_box& box) {
    auto* node = wlr_scene_buffer_create(m_images, image);
    if (!node) {
      return false;
    }
    wlr_scene_buffer_set_dest_size(node, box.width, box.height);
    wlr_scene_node_set_position(&node->node, box.x, box.y);
    return true;
  }

  bool CaptureOverlay::createRects(
      std::span<wlr_scene_rect*> rects, const std::array<float, 4>& color, float opacity, int radius
  ) {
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
  }
  void CaptureOverlay::hint(
      const wlr_box& output, double scale, const std::string& text, const wlr_box& avoid, HintPlacement placement
  ) {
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
    if (placement == HintPlacement::Selection) {
      m_hintAtTop = hitsBottom && !hitsTop;
    } else if (avoid.x + avoid.width > left - 20 && avoid.x < left + m_width + 20 && hitsTop != hitsBottom) {
      m_hintAtTop = hitsBottom;
    }
    const int top = m_hintAtTop ? output.y + 22 : output.y + output.height - m_height - 22;
    place(m_panel, left, top, m_width, m_height);
    wlr_scene_node_set_position(&m_label->node, left, top);
  }
} // namespace umbriel
