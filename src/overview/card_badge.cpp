#include "overview/card_badge.h"

#include "config/config.h"
#include "core/color.h"
#include "overview/card_layout.h"
#include "overview/preview_nodes.h"
#include "overview/zoom.h"
#include "scene/desktop_output.h"
#include "scene/text_buffer.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

namespace umbriel {

  void CardBadge::setLabel(std::string label, const DesktopOutput& output) {
    const bool changed = m_label != label;
    m_label = std::move(label);
    m_typed = 0;
    if (changed) {
      render(output);
    }
  }

  void CardBadge::setTyped(std::optional<size_t> count, const DesktopOutput& output) {
    const size_t shown = m_typed.value_or(0);
    m_typed = count;
    if (count.value_or(0) != shown) {
      render(output);
    }
  }

  void CardBadge::render(const DesktopOutput& output) {
    if (m_tree != nullptr) {
      wlr_scene_node_destroy(&m_tree->node);
    }
    m_tree = nullptr;
    m_rect = nullptr;
    m_text = nullptr;
    m_width = 0;
    m_height = 0;
    if (m_label.empty()) {
      return;
    }

    const double scale = std::max(1.0, std::ceil(static_cast<double>(output.wlr()->scale)));
    const size_t typed = std::min(m_typed.value_or(0), m_label.size());
    const std::string_view label(m_label);
    const auto& colors = config().colors;
    const std::array<float, 4>& badgeColor = colors.overview.badge;
    m_background = keycapBackgroundColor(colors.background, badgeColor);
    const std::string markup = std::format(
        "<span foreground='{}' weight='bold'>{}</span><span foreground='{}' weight='bold'>{}</span>",
        rgbaHex(colors.textPrimary), escapeMarkup(label.substr(0, typed)), rgbaHex(badgeColor),
        escapeMarkup(label.substr(typed))
    );
    TextBufferResult rendered = renderTextBuffer({
        .markup = markup,
        .font = "monospace 19",
        .maxWidth = 350,
        .padding = 0,
        .scale = scale,
        .bgA = 0.0,
    });
    if (rendered.buffer == nullptr) {
      return;
    }

    m_tree = wlr_scene_tree_create(m_parent);
    if (m_tree == nullptr) {
      wlr_buffer_drop(rendered.buffer);
      return;
    }
    // Keycap proportions: the label's line box sets the height, and the badge is never narrower than it is tall, so a
    // single character reads as a square.
    constexpr int kSidePad = 8;
    const int height = rendered.logicalHeight;
    const int width = std::max(rendered.logicalWidth + 2 * kSidePad, height);
    const std::array<float, 4> background = premultipliedTint(m_background, 1.0);
    m_rect = wlr_scene_rect_create(m_tree, width, height, background.data());
    m_text = wlr_scene_buffer_create(m_tree, rendered.buffer);
    wlr_buffer_drop(rendered.buffer);
    if (m_rect == nullptr || m_text == nullptr) {
      wlr_scene_node_destroy(&m_tree->node);
      m_tree = nullptr;
      m_rect = nullptr;
      m_text = nullptr;
      return;
    }

    wlr_scene_node_set_position(
        &m_text->node, (width - rendered.logicalWidth) / 2, (height - rendered.logicalHeight) / 2
    );
    wlr_scene_buffer_set_dest_size(m_text, rendered.logicalWidth, rendered.logicalHeight);
    m_text->point_accepts_input = rejectPreviewInput;
    m_width = width;
    m_height = height;
    wlr_scene_node_raise_to_top(&m_tree->node);
    wlr_scene_node_set_enabled(&m_tree->node, false);
  }

  void CardBadge::layout(const CardLayout& layout, const CardFrame& frame) {
    if (m_tree == nullptr) {
      return;
    }
    const auto alpha = static_cast<float>(layout.zoom.level());
    const wlr_box& box = frame.box;
    const int fullHeight = box.height + frame.titleBarHeight;
    const bool fits = box.width >= m_width + 2 * kCardControlMargin && fullHeight >= m_height + 2 * kCardControlMargin;
    const bool shown =
        !m_label.empty() && m_typed.has_value() && fits && !layout.zoom.closing() && layout.controls && alpha > 0.01F;
    wlr_scene_node_set_enabled(&m_tree->node, shown);
    if (!shown) {
      return;
    }
    // The badge hugs the card's top-left corner, the only corner the output clip or the top/overlay exclusive zones can
    // hide. On each axis it slides just far enough to clear the start of the usable area, never past the card's
    // opposite inset, where a card scrolled out of view keeps it. `fits` keeps the card-local bounds ordered.
    const wlr_box& usable = layout.metrics.usableBox;
    const int x = layout.spread ? kCardControlMargin : cardControlInset(box.x, box.width, m_width, usable.x);
    const int y = layout.spread ? kCardControlMargin
                                : cardControlInset(box.y - frame.titleBarHeight, fullHeight, m_height, usable.y);
    wlr_scene_node_set_position(&m_tree->node, x, y - frame.titleBarHeight);
    wlr_scene_buffer_set_opacity(m_text, alpha);
    const std::array<float, 4> background = premultipliedTint(m_background, alpha);
    wlr_scene_rect_set_color(m_rect, background.data());
    wlr_scene_rect_set_corner_radius(m_rect, std::min(frame.radius, std::min(m_width, m_height) / 2));
  }

} // namespace umbriel
