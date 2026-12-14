#include "scene/ssd_frame.h"

#include "config/config.h"
#include "config/store.h"
#include "scene/color.h"
#include "scene/effect_registry.h"

extern "C" {
#include <umbrielfx/render/effect.h>
}
#include "scene/tab_label_cache.h"
#include "scene/title_bar_icon.h"
#include "view/border_ring.h"
#include "wlr.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace umbriel {
  namespace {
    bool rejectInput(wlr_scene_buffer*, double*, double*) { return false; }
  } // namespace

  SsdFrame::SsdFrame(wlr_scene_tree* parent, std::shared_ptr<TabLabelCache> labels, wlr_scene_tree* inputParent)
      : m_backgroundTree(wlr_scene_tree_create(parent)), m_tree(wlr_scene_tree_create(parent)),
        m_gripTree(wlr_scene_tree_create(inputParent != nullptr ? inputParent : parent)), m_labels(std::move(labels)) {
    if (inputParent != nullptr && parent->node.parent == inputParent) {
      // Client surfaces and popups keep input priority over invisible resize grips.
      wlr_scene_node_place_below(&m_gripTree->node, &parent->node);
    }
    // The fill overlaps opaque borders at their antialiased inner edge.
    wlr_scene_node_lower_to_bottom(&m_backgroundTree->node);
    const float clear[4]{};
    m_background = wlr_scene_rect_create(m_backgroundTree, 1, 1, clear);
    m_close = wlr_scene_rect_create(m_tree, 1, 1, clear);
    m_maximize = wlr_scene_rect_create(m_tree, 1, 1, clear);
    m_minimize = wlr_scene_rect_create(m_tree, 1, 1, clear);
    for (auto*& grip : m_grips) {
      grip = wlr_scene_rect_create(m_gripTree, 1, 1, clear);
    }
    wlr_scene_node_set_enabled(&m_tree->node, false);
    wlr_scene_node_set_enabled(&m_backgroundTree->node, false);
    wlr_scene_node_set_enabled(&m_gripTree->node, false);
  }

  SsdFrame::~SsdFrame() {
    if (m_backdrop != nullptr) {
      effectRegistry().removeInstance(m_blur);
    }
    if (m_blur != nullptr) {
      wlr_scene_node_destroy(&m_blur->node);
    }
    wlr_scene_node_destroy(&m_gripTree->node);
    wlr_scene_node_destroy(&m_tree->node);
    wlr_scene_node_destroy(&m_backgroundTree->node);
    for (auto* buffer : m_iconBuffers) {
      if (buffer != nullptr) {
        wlr_buffer_unlock(buffer);
      }
    }
    setLabelBuffer(nullptr);
  }

  void SsdFrame::layout(const ViewChromeGeometry& geometry) {
    if (m_geometry == geometry) {
      return;
    }
    m_geometry = geometry;
    redraw();
  }
  void SsdFrame::setFocused(bool focused) {
    if (m_focused == focused) {
      return;
    }
    m_focused = focused;
    redraw();
  }
  void SsdFrame::setAlpha(float alpha) { setAlphas(alpha, alpha); }
  void SsdFrame::setOpaqueBorderInset(int inset) {
    if (m_opaqueBorderInset == inset) {
      return;
    }
    m_opaqueBorderInset = inset;
    wlr_scene_rect_set_clipped_region(
        m_background, frameClip(m_background->node.x, m_background->node.y, std::min(m_opaqueBorderInset, 1))
    );
    updateBlur();
  }
  void SsdFrame::setAlphas(float chromeAlpha, float blurAlpha) {
    chromeAlpha = std::clamp(chromeAlpha, 0.0F, 1.0F);
    blurAlpha = std::clamp(blurAlpha, 0.0F, 1.0F);
    if (m_alpha == chromeAlpha && m_blurAlpha == blurAlpha) {
      return;
    }
    m_alpha = chromeAlpha;
    m_blurAlpha = blurAlpha;
    updateColors();
  }
  void SsdFrame::setButtonAlpha(float alpha) {
    alpha = std::clamp(alpha, 0.0F, 1.0F);
    if (m_buttonAlpha == alpha) {
      return;
    }
    m_buttonAlpha = alpha;
    updateColors();
  }
  void SsdFrame::reloadConfig() { redraw(); }
  void SsdFrame::setAppIcon(std::shared_ptr<wlr_buffer> icon) {
    if (m_appIconBuffer == icon) {
      return;
    }
    if (m_appIcon != nullptr && icon != nullptr) {
      wlr_scene_buffer_set_buffer(m_appIcon, icon.get());
    } else if (m_appIcon != nullptr) {
      wlr_scene_node_destroy(&m_appIcon->node);
      m_appIcon = nullptr;
    }
    m_appIconBuffer = std::move(icon);
    redraw();
  }

  void SsdFrame::setTitle(std::string_view title) {
    if (m_title == title) {
      return;
    }
    m_title = title;
    redraw();
  }
  void SsdFrame::setResizable(bool resizable) {
    if (m_resizable == resizable) {
      return;
    }
    m_resizable = resizable;
    redraw();
  }
  void SsdFrame::setMaximizeEnabled(bool enabled) {
    if (m_maximizeEnabled == enabled) {
      return;
    }
    m_maximizeEnabled = enabled;
    updateColors();
  }
  void SsdFrame::setButtons(std::span<const TitleBarButton> buttons) {
    if (std::ranges::equal(m_buttons, buttons)) {
      return;
    }
    m_buttons.assign(buttons.begin(), buttons.end());
    redraw();
  }
  void SsdFrame::setMaximized(bool maximized) { m_maximized = maximized; }
  void SsdFrame::setHovered(SsdFramePart part) {
    if (m_hovered == part) {
      return;
    }
    m_hovered = part;
    updateColors();
  }
  void SsdFrame::setPressed(SsdFramePart part) {
    if (m_pressed == part) {
      return;
    }
    m_pressed = part;
    updateColors();
  }

  void SsdFrame::setBlurOptions(const SurfaceBlurOptions& options) {
    m_blurOptions = options;
    updateBlur();
  }
  void SsdFrame::setBlurLive(bool live) {
    m_blurLive = live;
    updateBlur();
  }

  void SsdFrame::setStyle(const Config::Appearance::TitleBar& style) {
    if (m_style == style) {
      return;
    }
    m_style = style;
    redraw();
  }

  void SsdFrame::setColors(const Config::Colors::TitleBar& colors) {
    if (m_colors == colors) {
      return;
    }
    m_colors = colors;
    redraw();
  }

  void SsdFrame::updateBlur() {
    const auto& cfg = config().appearance.blur;
    const auto& colors = m_colors;
    const float backgroundAlpha = (m_focused ? colors.background : colors.backgroundUnfocused)[3];
    fx_effect_shader* backdrop = m_blurOptions.backdropEffect.empty()
        ? nullptr
        : effectRegistry().preset(m_blurOptions.backdropEffect, EffectKind::Backdrop);
    // The title bar has its own transparency, independent of the client's opaque region or alpha mask.
    const bool enabled = m_tree->node.enabled
        && (backdrop != nullptr || (cfg.enabled && m_blurOptions.enabled.value_or(false)))
        && backgroundAlpha * m_alpha < 1.0F
        && backgroundAlpha >= m_blurOptions.ignoreAlpha;
    if (m_backdrop != nullptr && (!enabled || backdrop == nullptr)) {
      wlr_scene_node_set_animation(&m_blur->node, FX_SLOT_WINDOW, nullptr, nullptr);
      effectRegistry().removeInstance(m_blur);
      m_backdrop = nullptr;
    }
    if (!enabled) {
      if (m_blur != nullptr) {
        wlr_scene_node_set_enabled(&m_blur->node, false);
      }
      return;
    }
    if (m_blur == nullptr) {
      // Blur the backdrop below the window, excluding the window's own client content near the title bar seam.
      m_blur = wlr_scene_blur_create(m_tree->node.parent, m_background->width, m_background->height);
      if (m_blur == nullptr) {
        return;
      }
      wlr_scene_node_lower_to_bottom(&m_blur->node);
    }
    if (backdrop != nullptr && backdrop != m_backdrop) {
      const fx_animation_parameters parameters{};
      wlr_scene_node_set_animation(&m_blur->node, FX_SLOT_WINDOW, backdrop, &parameters);
      m_backdrop = backdrop;
    }
    wlr_scene_blur_set_strength(m_blur, cfg.enabled && m_blurOptions.enabled.value_or(false) ? 1.0F : 0.0F);
    wlr_scene_node_set_enabled(&m_blur->node, true);
    wlr_scene_node_set_position(
        &m_blur->node, m_tree->node.x + m_background->node.x, m_tree->node.y + m_background->node.y
    );
    wlr_scene_blur_set_size(m_blur, m_background->width, m_background->height);
    wlr_scene_blur_set_corner_radii(m_blur, m_background->corners);
    wlr_scene_blur_set_clipped_region(m_blur, m_background->clipped_region);
    wlr_scene_blur_set_should_only_blur_bottom_layer(
        m_blur, backdrop == nullptr && m_blurOptions.optimized.value_or(cfg.optimized) && !m_blurLive
    );
    wlr_scene_blur_set_alpha(m_blur, m_blurAlpha);
  }

  int SsdFrame::zoomed(int value) const { return static_cast<int>(std::lround(value * m_geometry.zoom)); }

  clipped_region SsdFrame::frameClip(int x, int y, int outset) const {
    outset = std::clamp(outset, 0, m_geometry.borderInset);
    const int radius = zoomed(nestedRadius(m_geometry.cornerRadius, m_geometry.borderInset - outset));
    if (radius <= 0) {
      return {};
    }
    return {
        .area =
            {zoomed(-outset) - x, zoomed(-m_geometry.titleBarHeight - outset) - y,
             zoomed(m_geometry.contentWidth + 2 * outset),
             zoomed(m_geometry.contentHeight + m_geometry.titleBarHeight + 2 * outset)},
        .corners = corner_radii_all(radius),
        .inside = true,
    };
  }

  void SsdFrame::clipBuffer(wlr_scene_buffer* buffer) const {
    const auto clip = frameClip(buffer->node.x, buffer->node.y);
    wlr_scene_buffer_set_corner_radii(buffer, clip.corners);
    wlr_scene_buffer_set_corner_box(buffer, clip.inside ? &clip.area : nullptr);
  }

  std::span<const TitleBarButton> SsdFrame::visibleButtons() const {
    const auto& style = m_style;
    return style.buttonGlyph != TitleBarButtonGlyph::Never || style.buttonBackground
        ? std::span<const TitleBarButton>(m_buttons)
        : std::span<const TitleBarButton>();
  }

  void SsdFrame::updateButtonIcon(TitleBarButton button, const std::array<float, 4>& color, float alpha, bool visible) {
    const auto index = static_cast<size_t>(button);
    auto*& icon = m_icons[index];
    const std::array<wlr_scene_rect*, kTitleBarButtonCount> backgrounds{m_minimize, m_maximize, m_close};
    const auto* background = backgrounds[index];
    if (!visible || !background->node.enabled) {
      if (icon != nullptr) {
        wlr_scene_node_set_enabled(&icon->node, false);
      }
      return;
    }
    const auto& style = m_style;
    const int size = titleBarButtonDiameter(m_geometry.titleBarHeight, style.buttonSize);
    const TitleBarGlyph glyph = titleBarGlyph(size, style.buttonGlyphSize, style.buttonGlyphStroke);
    const float scale = std::max(1.0F, m_geometry.scale);
    // At integer scales the symbol maps 1:1 onto the button. At fractional scales the button's physical size depends
    // on its position, and the renderer copies a buffer within one pixel of that size texel for texel, leaving the
    // symbol half a pixel off center. Twice the resolution makes it resample symmetrically instead.
    const int pixels = static_cast<int>(std::ceil(size * scale)) * (scale == std::floor(scale) ? 1 : 2);
    if (icon == nullptr
        || m_iconSizes[index] != pixels
        || m_iconColors[index] != color
        || m_iconGlyphs[index] != glyph) {
      wlr_buffer* buffer = renderTitleBarIcon(button, pixels, color, glyph);
      if (icon == nullptr) {
        icon = wlr_scene_buffer_create(m_tree, buffer);
        if (icon != nullptr) {
          icon->point_accepts_input = rejectInput;
        }
      } else {
        wlr_scene_buffer_set_buffer(icon, buffer);
      }
      if (icon == nullptr) {
        wlr_buffer_drop(buffer);
        return;
      }
      if (auto* previous = std::exchange(m_iconBuffers[index], wlr_buffer_lock(buffer)); previous != nullptr) {
        wlr_buffer_unlock(previous);
      }
      wlr_buffer_drop(buffer);
      m_iconSizes[index] = pixels;
      m_iconColors[index] = color;
      m_iconGlyphs[index] = glyph;
    }
    wlr_scene_buffer_set_dest_size(icon, background->width, background->height);
    wlr_scene_buffer_set_opacity(icon, alpha);
    wlr_scene_node_set_position(&icon->node, background->node.x, background->node.y);
    clipBuffer(icon);
    wlr_scene_node_set_enabled(&icon->node, true);
  }

  void SsdFrame::updateColors() {
    const auto& colors = m_colors;
    const auto& style = m_style;
    const bool backgrounds = style.buttonBackground;
    float color[4];
    const auto& background = m_focused ? colors.background : colors.backgroundUnfocused;
    premultiplied(color, background, m_alpha);
    wlr_scene_rect_set_color(m_background, color);
    const auto button = [&](wlr_scene_rect* rect, const std::array<float, 4>& base,
                            const std::array<float, 4>& idleGlyph, const std::array<float, 4>& hoverGlyph,
                            SsdFramePart part, bool enabled, TitleBarButton which) {
      const bool hovered = m_hovered == part;
      const bool pressed = m_pressed == part;
      premultiplied(
          color, titleBarButtonFill(base, background, hovered, pressed, enabled),
          backgrounds ? m_alpha * m_buttonAlpha : 0.0F
      );
      wlr_scene_rect_set_color(rect, color);
      const auto& glyphColor = enabled && (hovered || pressed) ? hoverGlyph : idleGlyph;
      const bool glyphVisible = style.buttonGlyph == TitleBarButtonGlyph::Always
          || (style.buttonGlyph == TitleBarButtonGlyph::Hover && (hovered || pressed));
      updateButtonIcon(which, glyphColor, m_alpha * m_buttonAlpha * (enabled ? 1.0F : 0.35F), glyphVisible);
    };
    button(
        m_close, colors.close, colors.closeGlyph, colors.closeGlyphHover, SsdFramePart::Close, true,
        TitleBarButton::Close
    );
    button(
        m_maximize, colors.maximize, colors.maximizeGlyph, colors.maximizeGlyphHover, SsdFramePart::Maximize,
        m_maximizeEnabled, TitleBarButton::Maximize
    );
    button(
        m_minimize, colors.minimize, colors.minimizeGlyph, colors.minimizeGlyphHover, SsdFramePart::Minimize, true,
        TitleBarButton::Minimize
    );
    if (m_label != nullptr) {
      wlr_scene_buffer_set_opacity(m_label, m_alpha);
    }
    if (m_appIcon != nullptr) {
      wlr_scene_buffer_set_opacity(m_appIcon, m_alpha);
    }
    updateBlur();
  }

  void SsdFrame::setLabelBuffer(wlr_buffer* buffer) {
    if (buffer == m_labelBuffer) {
      return;
    }
    if (m_labelBuffer != nullptr) {
      wlr_buffer_unlock(m_labelBuffer);
    }
    m_labelBuffer = buffer != nullptr ? wlr_buffer_lock(buffer) : nullptr;
  }

  void SsdFrame::redraw() {
    const auto& g = m_geometry;
    const int h = g.titleBarHeight;
    const bool available = !g.suppressed && g.contentWidth > 0 && g.contentHeight > 0;
    const bool shown = available && h > 0;
    wlr_scene_node_set_enabled(&m_tree->node, shown);
    wlr_scene_node_set_enabled(&m_backgroundTree->node, shown);
    wlr_scene_node_set_enabled(&m_gripTree->node, available && m_resizable && !m_preview);
    if (!available) {
      updateBlur();
      return;
    }
    wlr_scene_node_set_position(&m_tree->node, zoomed(g.contentX), zoomed(g.contentY));
    wlr_scene_node_set_position(&m_backgroundTree->node, zoomed(g.contentX), zoomed(g.contentY));
    wlr_scene_node_set_position(&m_gripTree->node, zoomed(g.contentX), zoomed(g.contentY));
    const auto place = [&](wlr_scene_rect* rect, const wlr_box& box) {
      wlr_scene_node_set_position(&rect->node, zoomed(box.x), zoomed(box.y));
      wlr_scene_rect_set_size(
          rect, std::max(1, zoomed(box.x + box.width) - zoomed(box.x)),
          std::max(1, zoomed(box.y + box.height) - zoomed(box.y))
      );
      rect->accepts_input = !m_preview;
    };
    const int band = g.borderInset + kSsdResizeBand;
    const std::array<wlr_box, 4> grips{{
        {-band, -h - band, g.contentWidth + 2 * band, band},
        {-band, g.contentHeight, g.contentWidth + 2 * band, band},
        {-band, -h, band, g.contentHeight + h},
        {g.contentWidth, -h, band, g.contentHeight + h},
    }};
    for (size_t i = 0; i < m_grips.size(); ++i) {
      place(m_grips[i], grips[i]);
      wlr_scene_node_set_enabled(&m_grips[i]->node, m_resizable && !m_preview);
    }
    if (!shown) {
      updateBlur();
      return;
    }
    place(m_background, {0, -h, g.contentWidth, h});
    wlr_scene_rect_set_clipped_region(
        m_background, frameClip(m_background->node.x, m_background->node.y, std::min(m_opaqueBorderInset, 1))
    );
    const auto& style = m_style;
    const int radius = nestedRadius(g.cornerRadius, g.borderInset);
    const bool hasIcon = style.showAppIcon && m_appIconBuffer != nullptr;
    const auto layoutContent = [&](int labelHeight, int labelWidth) {
      const int iconSize = hasIcon ? titleBarButtonDiameter(h, -1) : 0;
      auto layout = titleBarLayout(
          g.contentWidth, h, style.buttonPosition, visibleButtons(), style.buttonGeometry(), radius,
          std::max(labelHeight, iconSize)
      );
      if (hasIcon) {
        layoutAppIcon(layout, g.contentWidth, style.iconAlign, style.titleAlign, labelWidth);
      }
      return layout;
    };
    TitleBarLayout parts = layoutContent(0, -1);
    const auto drawButton = [&](wlr_scene_rect* button, const std::optional<wlr_box>& slot) {
      if (!slot) {
        wlr_scene_node_set_enabled(&button->node, false);
        return;
      }
      wlr_box box = *slot;
      box.y -= h;
      place(button, box);
      const int buttonRadius = style.buttonCornerRadius >= 0 ? style.buttonCornerRadius : g.cornerRadius;
      wlr_scene_rect_set_corner_radius(button, std::min(zoomed(box.width) / 2, zoomed(buttonRadius)));
      wlr_scene_rect_set_clipped_region(button, frameClip(button->node.x, button->node.y));
      wlr_scene_node_set_enabled(&button->node, true);
    };
    drawButton(m_close, parts.button(TitleBarButton::Close));
    drawButton(m_maximize, parts.button(TitleBarButton::Maximize));
    drawButton(m_minimize, parts.button(TitleBarButton::Minimize));
    const auto& colors = m_colors;
    TabLabelRequest request{
        .text = m_title,
        .color = m_focused ? colors.text : colors.textUnfocused,
        .font = style.font,
        .maxWidth = parts.title.width,
        .scale = std::max(1.0, std::ceil(static_cast<double>(g.scale))),
    };
    const TabLabel* label = m_labels->label(request);
    if (label != nullptr) {
      // The line's measured height determines how far the arc reaches into its horizontal space.
      parts = layoutContent(label->height, -1);
      if (label->width > parts.title.width) {
        request.maxWidth = parts.title.width;
        label = m_labels->label(request);
      }
    }
    // Pango can return the ellipsis width even when the available space is smaller.
    if (label != nullptr && label->width > parts.title.width) {
      label = nullptr;
    }
    if (parts.appIcon && style.iconAlign == TitleAlign::Center && style.titleAlign == TitleAlign::Center) {
      parts = layoutContent(label != nullptr ? label->height : 0, label != nullptr ? label->width : 0);
    }
    if (parts.appIcon && m_appIcon == nullptr) {
      m_appIcon = wlr_scene_buffer_create(m_tree, m_appIconBuffer.get());
      if (m_appIcon != nullptr) {
        m_appIcon->point_accepts_input = rejectInput;
      }
    }
    if (parts.appIcon && m_appIcon != nullptr) {
      const auto& box = *parts.appIcon;
      const int size = std::max(1, zoomed(box.width));
      wlr_scene_buffer_set_dest_size(m_appIcon, size, size);
      wlr_scene_node_set_position(&m_appIcon->node, zoomed(box.x), zoomed(box.y - h));
      clipBuffer(m_appIcon);
    }
    if (m_appIcon != nullptr) {
      wlr_scene_node_set_enabled(&m_appIcon->node, parts.appIcon.has_value());
    }
    if (label == nullptr) {
      if (m_label != nullptr) {
        wlr_scene_node_destroy(&m_label->node);
        m_label = nullptr;
      }
      setLabelBuffer(nullptr);
    } else {
      if (m_label == nullptr) {
        m_label = wlr_scene_buffer_create(m_tree, label->buffer);
        m_label->point_accepts_input = rejectInput;
        wlr_scene_node_lower_to_bottom(&m_label->node);
      } else if (label->buffer != m_labelBuffer) {
        // Setting a buffer drops the uploaded texture, so only a different label is set.
        wlr_scene_buffer_set_buffer(m_label, label->buffer);
      }
      setLabelBuffer(label->buffer);
      wlr_scene_buffer_set_dest_size(m_label, std::max(1, zoomed(label->width)), std::max(1, zoomed(label->height)));
      const int x = titleBarLabelX(parts, g.contentWidth, label->width, style.titleAlign);
      wlr_scene_node_set_position(&m_label->node, zoomed(x), zoomed(-h + (h - label->height) / 2));
      clipBuffer(m_label);
    }
    updateColors();
  }

  bool SsdFrame::contains(const wlr_scene_node* node) const {
    for (const wlr_scene_node* current = node; current != nullptr;
         current = current->parent != nullptr ? &current->parent->node : nullptr) {
      if (current == &m_tree->node || current == &m_backgroundTree->node || current == &m_gripTree->node) {
        return true;
      }
    }
    return false;
  }
  SsdFramePoint SsdFrame::pointAt(double x, double y) const {
    if (m_preview || m_geometry.suppressed || (!m_tree->node.enabled && !m_gripTree->node.enabled)) {
      return {};
    }
    const auto& style = m_style;
    return ssdFramePointAt(
        m_geometry.contentWidth, m_geometry.contentHeight, m_geometry.titleBarHeight, m_geometry.borderInset,
        m_resizable, style.buttonPosition, visibleButtons(), style.buttonGeometry(), x, y,
        nestedRadius(m_geometry.cornerRadius, m_geometry.borderInset)
    );
  }

  void SsdFrame::snapshot(wlr_scene_tree* parent) const {
    if (!m_tree->node.enabled) {
      return;
    }
    auto* tree = parent;
    auto* backgroundTree = wlr_scene_tree_create(parent);
    wlr_scene_node_lower_to_bottom(&backgroundTree->node);
    if (m_blur != nullptr && m_blur->node.enabled && m_backdrop == nullptr) {
      auto* copy = wlr_scene_blur_create(backgroundTree, m_blur->width, m_blur->height);
      if (copy != nullptr) {
        wlr_scene_node_lower_to_bottom(&copy->node);
        wlr_scene_blur_set_corner_radii(copy, m_blur->corners);
        wlr_scene_blur_set_clipped_region(copy, m_blur->clipped_region);
        wlr_scene_blur_set_alpha(copy, m_blur->alpha);
        wlr_scene_blur_set_should_only_blur_bottom_layer(copy, m_blur->should_only_blur_bottom_layer);
        wlr_scene_node_set_position(&copy->node, m_blur->node.x, m_blur->node.y);
      }
    }
    for (const auto* source : {m_background, m_close, m_maximize, m_minimize}) {
      if (!source->node.enabled) {
        continue;
      }
      auto* copy = wlr_scene_rect_create(
          source == m_background ? backgroundTree : tree, source->width, source->height, source->color
      );
      copy->accepts_input = false;
      wlr_scene_rect_set_corner_radii(copy, source->corners);
      wlr_scene_rect_set_clipped_region(copy, source->clipped_region);
      wlr_scene_node_set_position(&copy->node, m_tree->node.x + source->node.x, m_tree->node.y + source->node.y);
    }
    const auto copyBuffer = [&](const wlr_scene_buffer* source) {
      if (source == nullptr || !source->node.enabled || source->buffer == nullptr) {
        return;
      }
      auto* copy = wlr_scene_buffer_create(tree, source->buffer);
      copy->point_accepts_input = rejectInput;
      wlr_scene_buffer_set_dest_size(copy, source->dst_width, source->dst_height);
      wlr_scene_buffer_set_opacity(copy, source->opacity);
      wlr_scene_buffer_set_corner_radii(copy, source->corners);
      wlr_scene_buffer_set_corner_box(copy, &source->corner_box);
      wlr_scene_node_set_position(&copy->node, m_tree->node.x + source->node.x, m_tree->node.y + source->node.y);
    };
    copyBuffer(m_label);
    copyBuffer(m_appIcon);
    for (const auto* icon : m_icons) {
      copyBuffer(icon);
    }
  }
  std::unique_ptr<ViewChromeAttachment> SsdFrame::makePreview(wlr_scene_tree* parent) const {
    auto preview = std::make_unique<SsdFrame>(parent, m_labels);
    preview->m_preview = true;
    preview->m_configGeneration = configStore().generation();
    syncPreview(*preview);
    return preview;
  }
  void SsdFrame::syncPreview(ViewChromeAttachment& preview) const {
    if (auto* frame = dynamic_cast<SsdFrame*>(&preview)) {
      frame->setTitle(m_title);
      frame->setAppIcon(m_appIconBuffer);
      frame->setResizable(false);
      frame->setMaximizeEnabled(m_maximizeEnabled);
      frame->setButtons(m_buttons);
      frame->setMaximized(m_maximized);
      frame->setFocused(m_focused);
      frame->setOpaqueBorderInset(m_opaqueBorderInset);
      frame->setBlurOptions(m_blurOptions);
      frame->setStyle(m_style);
      frame->setColors(m_colors);
      if (const uint64_t generation = configStore().generation(); frame->m_configGeneration != generation) {
        frame->m_configGeneration = generation;
        frame->reloadConfig();
      }
    }
  }
} // namespace umbriel
