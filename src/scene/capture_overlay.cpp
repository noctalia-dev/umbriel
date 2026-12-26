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
    return createLabel(m_hint, config().colors.background, 0.96F, std::min(config().appearance.cornerRadius, 14));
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

  bool CaptureOverlay::createLabel(Label& label, const std::array<float, 4>& color, float opacity, int radius) {
    if (!createRects({&label.panel, 1}, color, opacity, radius)) {
      return false;
    }
    label.buffer = wlr_scene_buffer_create(m_controls, nullptr);
    return label.buffer != nullptr;
  }

  bool CaptureOverlay::setText(
      Label& label, const std::string& text, const LabelStyle& style, const wlr_box& output, double scale
  ) {
    wlr_scene_node_set_enabled(&label.buffer->node, !text.empty());
    if (text.empty()) {
      wlr_scene_node_set_enabled(&label.panel->node, false);
      return false;
    }
    const double density = std::ceil(scale);
    if (label.text != text || label.scale != density || label.width > output.width) {
      auto rendered = renderTextBuffer(
          {.markup = std::format("<span foreground='{}'>{}</span>", rgbaHex(style.color), text),
           .font = style.font,
           .maxWidth = std::max(1, output.width - 48),
           .padding = style.padding,
           .scale = density}
      );
      if (!rendered.buffer) {
        return false;
      }
      label.width = rendered.logicalWidth;
      label.height = rendered.logicalHeight;
      label.text = text;
      label.scale = density;
      wlr_scene_buffer_set_buffer(label.buffer, rendered.buffer);
      wlr_buffer_drop(rendered.buffer);
      wlr_scene_buffer_set_dest_size(label.buffer, label.width, label.height);
    }
    return true;
  }

  void CaptureOverlay::placeLabel(const Label& label, int x, int y) {
    place(label.panel, x, y, label.width, label.height);
    wlr_scene_node_set_position(&label.buffer->node, x, y);
  }

  wlr_box CaptureOverlay::hint(
      const wlr_box& output, double scale, const std::string& text, const wlr_box& avoid, HintPlacement placement
  ) {
    const LabelStyle style{.color = config().colors.textPrimary, .font = "Sans Bold 10", .padding = 10};
    if (!setText(m_hint, text, style, output, scale)) {
      return {};
    }
    const int width = m_hint.width;
    const int height = m_hint.height;
    const int left = output.x + (output.width - width) / 2;
    const bool hitsBottom = avoid.y + avoid.height > output.y + output.height - height - 42;
    const bool hitsTop = avoid.y <= output.y + height + 42;
    if (placement == HintPlacement::Selection) {
      m_hintAtTop = hitsBottom && !hitsTop;
    } else if (avoid.x + avoid.width > left - 20 && avoid.x < left + width + 20 && hitsTop != hitsBottom) {
      m_hintAtTop = hitsBottom;
    }
    const int top = m_hintAtTop ? output.y + 22 : output.y + output.height - height - 22;
    placeLabel(m_hint, left, top);
    return {left, top, width, height};
  }
} // namespace umbriel
