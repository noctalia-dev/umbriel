#include "overview/card_controls.h"

#include "config/config.h"
#include "core/color.h"
#include "overview/app_icons.h"
#include "overview/card_layout.h"
#include "overview/preview_nodes.h"
#include "overview/zoom.h"
#include "scene/desktop_output.h"
#include "scene/text_buffer.h"
#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

namespace umbriel {

  namespace {
    // A width no caption reaches, to measure one uncut. Pango widths are in 1/1024 pixel units in an int.
    constexpr int kUncutCaptionWidth = 1 << 16;
  } // namespace

  bool CardControls::ensureTree() {
    if (m_tree != nullptr) {
      return true;
    }
    m_tree = wlr_scene_tree_create(m_parent);
    if (m_tree == nullptr) {
      return false;
    }
    // Both backgrounds first, so the glyph and title buffers created later draw above them.
    const float clear[4] = {};
    m_closeBackground = wlr_scene_rect_create(m_tree, 1, 1, clear);
    m_captionBackground = wlr_scene_rect_create(m_tree, 1, 1, clear);
    return true;
  }

  bool CardControls::closesAt(double x, double y) const {
    return m_tree != nullptr && m_tree->node.enabled && m_closeShown && boxContains(m_closeBox, x, y);
  }

  void CardControls::refreshIcon() {
    if (m_appIcon == nullptr) {
      return;
    }
    wlr_buffer* image = m_icons.get(m_view, m_appIconPixels, false);
    if (image == nullptr || m_appIcon->buffer != image) {
      wlr_scene_buffer_set_buffer(m_appIcon, image);
    }
  }

  void CardControls::layout(const CardLayout& layout, const CardFrame& frame, int badgeHeight) {
    const auto alpha = static_cast<float>(layout.zoom.level());
    if (layout.zoom.closing() || !layout.controls || alpha <= 0.01F) {
      if (m_tree != nullptr) {
        wlr_scene_node_set_enabled(&m_tree->node, false);
      }
      return;
    }
    if (!ensureTree()) {
      return;
    }
    wlr_scene_node_set_enabled(&m_tree->node, true);
    wlr_scene_node_raise_to_top(&m_tree->node);
    const int width = frame.box.width;
    const int height = frame.box.height;
    const double scale = std::max(1.0, std::ceil(static_cast<double>(layout.output.wlr()->scale)));
    const int closeHeight = layoutClose(layout, frame);

    // Title pill along the bottom edge.
    const int maxWidth = width - 4 * kCardControlMargin;
    bool captionOn = config().overview.titles && maxWidth > 0;
    if (captionOn) {
      renderCaption(maxWidth, scale);
    }
    captionOn = captionOn && m_caption != nullptr;
    const int pillWidth = captionOn ? m_caption->dst_width + 2 * kCardControlMargin : 0;
    const int pillHeight = captionOn ? m_caption->dst_height + kCardControlMargin : 0;
    // Leave the top row to the badge and close button.
    captionOn = captionOn && height >= pillHeight + closeHeight + 3 * kCardControlMargin;
    if (m_caption != nullptr) {
      wlr_scene_node_set_enabled(&m_caption->node, captionOn);
    }
    if (m_captionBackground != nullptr) {
      wlr_scene_node_set_enabled(&m_captionBackground->node, captionOn);
    }
    if (layout.spread && config().overview.spread.showAppIcon) {
      const int top = std::max(badgeHeight, closeHeight) + 2 * kCardControlMargin;
      const int bottom = height - kCardControlMargin - (captionOn ? pillHeight + kCardControlMargin : 0);
      layoutIcon(layout, width, top, bottom, scale);
    }
    if (captionOn) {
      layoutCaption(
          layout, frame, {(width - pillWidth) / 2, height - pillHeight - kCardControlMargin, pillWidth, pillHeight}
      );
    }
  }

  // Close button, in the top corner opposite the shortcut badge, sized, rounded, and colored like the title-bar close
  // button. Returns the height it takes, zero when the card has no room for one.
  int CardControls::layoutClose(const CardLayout& layout, const CardFrame& frame) {
    const auto alpha = static_cast<float>(layout.zoom.level());
    const auto& colors = config().colors;
    const auto& style = config().appearance.titleBar;
    const wlr_box& box = frame.box;
    const int fullHeight = box.height + frame.titleBarHeight;
    const int size = titleBarButtonDiameter(style.height, style.buttonSize);
    const int radius = std::min(
        size / 2, style.buttonCornerRadius >= 0 ? style.buttonCornerRadius : m_view.chrome().decoration().cornerRadius()
    );
    m_closeShown = config().overview.closeButtons
        && box.width >= 2 * size + 3 * kCardControlMargin
        && fullHeight >= size + 2 * kCardControlMargin;
    const bool hovered = layout.closeHovered;
    const bool pressed = layout.closePressed;
    const bool glyphShown = m_closeShown
        && (style.buttonGlyph == TitleBarButtonGlyph::Always
            || (style.buttonGlyph == TitleBarButtonGlyph::Hover && (hovered || pressed)));
    const auto& glyphColor = hovered || pressed ? colors.titleBar.closeGlyphHover : colors.titleBar.closeGlyph;
    const double scale = std::max(1.0, std::ceil(static_cast<double>(layout.output.wlr()->scale)));
    const int pixels = static_cast<int>(std::lround(size * scale));
    const TitleBarGlyph glyph = titleBarGlyph(size, style.buttonGlyphSize, style.buttonGlyphStroke);
    if (glyphShown
        && (m_closeIcon == nullptr
            || m_closeIconPixels != pixels
            || m_closeGlyph != glyph
            || m_closeGlyphColor != glyphColor)) {
      if (wlr_buffer* buffer = renderTitleBarIcon(TitleBarButton::Close, pixels, glyphColor, glyph)) {
        if (m_closeIcon == nullptr) {
          m_closeIcon = wlr_scene_buffer_create(m_tree, buffer);
          if (m_closeIcon != nullptr) {
            m_closeIcon->point_accepts_input = rejectPreviewInput;
          }
        } else {
          wlr_scene_buffer_set_buffer(m_closeIcon, buffer);
        }
        wlr_buffer_drop(buffer);
        m_closeIconPixels = pixels;
        m_closeGlyph = glyph;
        m_closeGlyphColor = glyphColor;
      }
    }
    const int x = box.width - size - kCardControlMargin;
    // `m_closeShown` keeps the clamp bounds ordered.
    const int y = (layout.spread || !m_closeShown
                       ? kCardControlMargin
                       : cardControlInset(box.y - frame.titleBarHeight, fullHeight, size, layout.metrics.usableBox.y))
        - frame.titleBarHeight;
    m_closeBox = {box.x + x, box.y + y, size, size};
    if (m_closeBackground != nullptr) {
      wlr_scene_node_set_enabled(&m_closeBackground->node, m_closeShown && style.buttonBackground);
      wlr_scene_rect_set_size(m_closeBackground, size, size);
      wlr_scene_rect_set_corner_radius(m_closeBackground, radius);
      // Hover and press tint the button the way a title bar tints its own.
      const std::array<float, 4> background = premultipliedTint(
          titleBarButtonFill(colors.titleBar.close, colors.titleBar.background, hovered, pressed), alpha
      );
      wlr_scene_rect_set_color(m_closeBackground, background.data());
      wlr_scene_node_set_position(&m_closeBackground->node, x, y);
    }
    if (m_closeIcon != nullptr) {
      wlr_scene_node_set_enabled(&m_closeIcon->node, glyphShown);
      wlr_scene_buffer_set_dest_size(m_closeIcon, size, size);
      wlr_scene_node_set_position(&m_closeIcon->node, x, y);
      wlr_scene_buffer_set_opacity(m_closeIcon, alpha);
    }
    return m_closeShown ? size : 0;
  }

  void CardControls::renderCaption(int maxWidth, double scale) {
    const char* title = m_view.role().title();
    std::string markup = std::format(
        "<span foreground='{}'>{}</span>", rgbaHex(config().colors.textPrimary),
        escapeMarkup(title != nullptr ? title : "Window")
    );
    const std::string& font = config().appearance.titleBar.font;
    const bool sameText =
        m_caption != nullptr && markup == m_captionMarkup && font == m_captionFont && scale == m_captionScale;
    const bool sameCut =
        maxWidth == m_captionMaxWidth || (m_captionUncutWidth <= maxWidth && m_captionUncutWidth <= m_captionMaxWidth);
    if (sameText && sameCut) {
      return;
    }
    TextBufferParams params{
        .markup = std::move(markup),
        .font = font,
        .maxWidth = maxWidth,
        .padding = 0,
        .scale = scale,
        .ellipsize = true,
        .bgA = 0.0,
    };
    TextBufferResult rendered = renderTextBuffer(params);
    if (rendered.buffer == nullptr) {
      return;
    }
    if (m_caption == nullptr) {
      m_caption = wlr_scene_buffer_create(m_tree, rendered.buffer);
      if (m_caption != nullptr) {
        m_caption->point_accepts_input = rejectPreviewInput;
      }
    } else {
      wlr_scene_buffer_set_buffer(m_caption, rendered.buffer);
    }
    wlr_buffer_drop(rendered.buffer);
    if (m_caption != nullptr) {
      wlr_scene_buffer_set_dest_size(m_caption, rendered.logicalWidth, rendered.logicalHeight);
    }
    if (!sameText) {
      params.maxWidth = kUncutCaptionWidth;
      m_captionUncutWidth = measureTextBuffer(params).logicalWidth;
    }
    m_captionMarkup = std::move(params.markup);
    m_captionFont = font;
    m_captionMaxWidth = maxWidth;
    m_captionScale = scale;
  }

  void CardControls::layoutCaption(const CardLayout& layout, const CardFrame& frame, const wlr_box& pill) {
    const auto alpha = static_cast<float>(layout.zoom.level());
    if (m_captionBackground != nullptr) {
      wlr_scene_rect_set_size(m_captionBackground, pill.width, pill.height);
      wlr_scene_node_set_position(&m_captionBackground->node, pill.x, pill.y);
      const std::array<float, 4> background = premultipliedTint(config().colors.background, alpha);
      wlr_scene_rect_set_color(m_captionBackground, background.data());
      wlr_scene_rect_set_corner_radius(m_captionBackground, std::min(frame.radius, pill.height / 2));
    }
    wlr_scene_node_set_position(&m_caption->node, pill.x + kCardControlMargin, pill.y + kCardControlMargin / 2);
    wlr_scene_buffer_set_opacity(m_caption, alpha);
  }

  void CardControls::layoutIcon(const CardLayout& layout, int width, int top, int bottom, double scale) {
    constexpr int kMaxSize = 48;
    const int size = std::min({kMaxSize, width / 5, bottom - top});
    const bool fits = size >= 16;
    if (fits && m_appIcon == nullptr) {
      m_appIcon = wlr_scene_buffer_create(m_tree, nullptr);
      if (m_appIcon != nullptr) {
        m_appIcon->point_accepts_input = rejectPreviewInput;
      }
    }
    if (m_appIcon == nullptr) {
      return;
    }
    wlr_scene_node_set_enabled(&m_appIcon->node, fits);
    if (!fits) {
      return;
    }
    // Animate the destination, keeping the source resolution fixed for this output.
    const int pixels = static_cast<int>(kMaxSize * scale);
    if (pixels != m_appIconPixels) {
      m_appIconPixels = pixels;
      refreshIcon();
    }
    wlr_scene_buffer_set_dest_size(m_appIcon, size, size);
    wlr_scene_node_set_position(&m_appIcon->node, (width - size) / 2, bottom - size);
    wlr_scene_buffer_set_opacity(m_appIcon, static_cast<float>(layout.zoom.level()));
  }

} // namespace umbriel
