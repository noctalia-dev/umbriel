#include "scene/region_overlay.h"

#include "config/config.h"
#include "wlr.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>

namespace umbriel {
  // Center the handles on the outside stroke and leave four pixels visible beyond each side.
  int RegionOverlay::handleOffset() const { return static_cast<int>(std::ceil(borderWidth * 0.5F)); }
  int RegionOverlay::handleRadius() const { return std::max(5, handleOffset() + 4); }
  int RegionOverlay::handleReach() const { return handleOffset() + handleRadius(); }

  bool RegionOverlay::create(CaptureOverlay& overlay) {
    const auto& colors = config().colors;
    if (!overlay.createRects(m_shade, colors.background, dimOpacity, 0)
        || !overlay.createRects(m_edges, colors.accentPrimary, 1.0F, 0)
        || !overlay.createRects(m_handles, colors.accentPrimary, 1.0F, handleRadius())) {
      return false;
    }
    // Dimming affects the image only. Keep the hint and dimensions readable even at full opacity.
    for (auto* shade : m_shade) {
      wlr_scene_node_lower_to_bottom(&shade->node);
    }
    for (auto* edge : m_edges) {
      wlr_scene_node_raise_to_top(&edge->node);
    }
    return true;
  }
  void RegionOverlay::update(
      CaptureOverlay& overlay, const wlr_box& bounds, const wlr_box& selection, const wlr_box& output, double scale,
      bool confirm, int width, int height, bool pickOutput, Shortcuts shortcuts
  ) {
    const auto [x, y, w, h] = selection;
    const bool selected = w > 0 && h > 0;
    const int right = x + w;
    const int bottom = y + h;
    const int line = selected ? static_cast<int>(std::ceil(borderWidth)) : 0;
    CaptureOverlay::place(m_shade[0], bounds.x, bounds.y, bounds.width, selected ? y - bounds.y : bounds.height);
    CaptureOverlay::place(m_shade[1], bounds.x, bottom, bounds.width, selected ? bounds.y + bounds.height - bottom : 0);
    CaptureOverlay::place(m_shade[2], bounds.x, y, x - bounds.x, selected ? h : 0);
    CaptureOverlay::place(m_shade[3], right, y, bounds.x + bounds.width - right, selected ? h : 0);
    CaptureOverlay::place(m_edges[0], x, y - line, w, line);
    CaptureOverlay::place(m_edges[1], x, bottom, w, line);
    CaptureOverlay::place(m_edges[2], x - line, y - line, line, h + 2 * line);
    CaptureOverlay::place(m_edges[3], right, y - line, line, h + 2 * line);
    // Keep fractional strokes flush with the crop at every output scale.
    if (line > 0 && static_cast<float>(line) != borderWidth) {
      const double inset = line - static_cast<double>(borderWidth);
      const double thickness = borderWidth / static_cast<double>(line);
      const double length = (h + 2.0 * borderWidth) / (h + 2.0 * line);
      wlr_scene_node_set_fractional_transform(&m_edges[0]->node, 0, inset, 1, thickness);
      wlr_scene_node_set_fractional_transform(&m_edges[1]->node, 0, 0, 1, thickness);
      wlr_scene_node_set_fractional_transform(&m_edges[2]->node, inset, inset, thickness, length);
      wlr_scene_node_set_fractional_transform(&m_edges[3]->node, 0, inset, thickness, length);
    }
    const int offset = handleOffset();
    const int radius = handleRadius();
    const int minSpan = std::max(32, 4 * radius - 2 * offset);
    const std::array xs{x - offset, x + w / 2, right + offset};
    const std::array ys{y - offset, y + h / 2, bottom + offset};
    size_t i = 0;
    for (int row = 0; row < 3; ++row) {
      for (int col = 0; col < 3; ++col) {
        if (row == 1 && col == 1) {
          continue;
        }
        // A drag that captures on release leaves nothing to resize.
        const bool visible = confirm && selected && (row != 1 || h > minSpan) && (col != 1 || w > minSpan);
        const int size = visible ? 2 * radius : 0;
        CaptureOverlay::place(m_handles[i++], xs[col] - radius, ys[row] - radius, size, size);
      }
    }
    std::string text;
    if (pickOutput) {
      text = "Click to capture display     Esc  Cancel";
    } else {
      if (selected && showDimensions) {
        text = std::format("{} × {} px", width, height);
      }
      if (showHint) {
        if (!text.empty()) {
          text += "     ";
        }
        if (!selected) {
          text += "Drag to select     Ctrl+A  Select all";
        } else if (confirm) {
          text += "Enter  Capture";
          if (shortcuts.copy) {
            text += "     Ctrl+C  Copy";
          }
          if (shortcuts.save) {
            text += "     Ctrl+S  Save";
          }
        } else {
          text += "Release to capture";
        }
        text += "     Esc  Cancel";
      }
    }
    overlay.hint(output, scale, text, selection, CaptureOverlay::HintPlacement::Selection);
  }

} // namespace umbriel
