#include "view/decoration.h"

#include "config/config.h"
#include "scene/border_rect.h"
#include "scene/color.h"

extern "C" {
#include <umbrielfx/types/fx/clipped_region.h>
}

// clang-format off
#include "wlr.h"
// clang-format on

namespace umbriel {
  namespace {
    constexpr float kCornerMaskShade = 0.5F;

    void cornerMaskColor(const std::array<float, 4>& unfocused, float alpha, float out[4]) {
      const std::array<float, 4> shaded{
          unfocused[0] * kCornerMaskShade,
          unfocused[1] * kCornerMaskShade,
          unfocused[2] * kCornerMaskShade,
          unfocused[3],
      };
      premultiplied(out, shaded, alpha);
    }
  } // namespace

  // Borders
  void ViewDecoration::ensureBorders(wlr_scene_tree* parent) {
    if (m_borderTree != nullptr) {
      return;
    }
    float maskColor[4];
    cornerMaskColor(m_borderColors.unfocused, 1.0F, maskColor);
    m_cornerMask = wlr_scene_rect_create(parent, 0, 0, maskColor);
    wlr_scene_node_lower_to_bottom(&m_cornerMask->node);
    wlr_scene_node_set_enabled(&m_cornerMask->node, false);

    m_borderTree = wlr_scene_tree_create(parent);
    float innerColor[4];
    float outerColor[4];
    premultiplied(innerColor, config().colors.border.unfocused, 1.0F);
    premultiplied(outerColor, config().colors.border.outer, 1.0F);
    m_border = wlr_scene_border_create(m_borderTree, innerColor, outerColor);
    // The punched hole protects client content, so keep the border above the
    // toplevel surface that would otherwise cover its outermost pixels.
    wlr_scene_node_raise_to_top(&m_borderTree->node);
  }

  bool ViewDecoration::bordersVisible() const { return m_borderTree != nullptr && m_borderTree->node.enabled; }

  void ViewDecoration::setBordersEnabled(bool enabled) {
    if (m_borderTree != nullptr) {
      wlr_scene_node_set_enabled(&m_borderTree->node, enabled);
    }
    if (m_cornerMask != nullptr) {
      wlr_scene_node_set_enabled(
          &m_cornerMask->node,
          enabled
              && m_attachedEdges != WLR_EDGE_NONE
              && m_cornerRadius > 0
              && m_cornerMask->width > 0
              && m_cornerMask->height > 0
      );
    }
  }

  void ViewDecoration::updateBorderGeometry(int contentWidth, int contentHeight, const ChromeFrame& frame) {
    if (m_border == nullptr) {
      return;
    }

    applyBorderGeometry(
        m_border,
        makeFrameRing(
            contentWidth, contentHeight, frame, m_cornerRadius, m_borderWidth, m_outerBorderWidth, m_borderPadding
        ),
        m_borderWidth, m_outerBorderWidth
    );

    if (m_cornerMask != nullptr) {
      const FrameExtension ext = frame.borderExtension();
      const int framedWidth = contentWidth + ext.left + ext.right;
      const int framedHeight = contentHeight + ext.top + ext.bottom;
      const bool showMask = bordersVisible()
          && m_attachedEdges != WLR_EDGE_NONE
          && m_cornerRadius > 0
          && framedWidth > 0
          && framedHeight > 0;
      wlr_scene_node_set_enabled(&m_cornerMask->node, showMask);
      if (showMask) {
        const int totalBorder = totalBorderWidth();
        const int width = framedWidth + 2 * totalBorder;
        const int height = framedHeight + 2 * totalBorder;
        wlr_scene_node_set_position(&m_cornerMask->node, -ext.left - totalBorder, -ext.top - totalBorder);
        wlr_scene_rect_set_size(m_cornerMask, width, height);
        const int topLeft = (m_attachedEdges & (WLR_EDGE_TOP | WLR_EDGE_LEFT)) != 0 ? 0 : m_cornerRadius;
        const int topRight = (m_attachedEdges & (WLR_EDGE_TOP | WLR_EDGE_RIGHT)) != 0 ? 0 : m_cornerRadius;
        const int bottomRight = (m_attachedEdges & (WLR_EDGE_BOTTOM | WLR_EDGE_RIGHT)) != 0 ? 0 : m_cornerRadius;
        const int bottomLeft = (m_attachedEdges & (WLR_EDGE_BOTTOM | WLR_EDGE_LEFT)) != 0 ? 0 : m_cornerRadius;
        wlr_scene_rect_set_corner_radii(m_cornerMask, corner_radii_new(topLeft, topRight, bottomRight, bottomLeft));
        // Punch out the rounded outer contour so the mask only fills the concave corner wedges and never tints
        // translucent or blurred window interiors.
        wlr_scene_rect_set_clipped_region(
            m_cornerMask,
            clipped_region{
                .area = {0, 0, width, height},
                .corners = corner_radii_new(m_cornerRadius, m_cornerRadius, m_cornerRadius, m_cornerRadius),
                .inside = false,
            }
        );
      }
    }
  }

  void ViewDecoration::setBorderRawColors(
      const std::array<float, 4>& inner, const std::array<float, 4>& outer, float alpha
  ) {
    if (m_border == nullptr) {
      return;
    }
    float innerColor[4];
    float outerColor[4];
    premultiplied(innerColor, inner, alpha);
    premultiplied(outerColor, outer, alpha);
    wlr_scene_border_set_colors(m_border, innerColor, outerColor);
    if (m_cornerMask != nullptr) {
      float maskColor[4];
      cornerMaskColor(m_borderColors.unfocused, alpha, maskColor);
      wlr_scene_rect_set_color(m_cornerMask, maskColor);
    }
  }

  void ViewDecoration::snapshotBorders(
      wlr_scene_tree* snapshot, const std::array<float, 4>& innerColor, const std::array<float, 4>& outerColor,
      float opacity, std::vector<BorderSnapshot>& out
  ) const {
    if (!bordersVisible() || m_border == nullptr) {
      return;
    }
    // Straight colours at the opacity the ring is drawn with right now, so the fade starts from what is on screen
    // and stays in step with the content buffers, which keep their current opacity as their base.
    snapshotBorder(
        snapshot, *m_border, m_borderTree->node.x + m_border->node.x, m_borderTree->node.y + m_border->node.y,
        &m_borderTree->node,
        {
            .innerColor = innerColor,
            .outerColor = outerColor,
            .innerWidth = m_borderWidth,
            .outerWidth = m_outerBorderWidth,
            .cornerRadius = m_cornerRadius,
            .padding = m_borderPadding,
        },
        opacity, out
    );
  }

  bool ViewDecoration::setBorderPadding(int padding) {
    if (padding == m_borderPadding) {
      return false;
    }
    m_borderPadding = padding;
    return true;
  }

  bool ViewDecoration::setAttachedEdges(std::uint32_t edges) {
    if (edges == m_attachedEdges) {
      return false;
    }
    m_attachedEdges = edges;
    return true;
  }

  bool ViewDecoration::applyRule(const ResolvedWindowRule& rule) {
    const auto& border = config().colors.border;
    m_borderColors = {
        .focused = rule.borderColorFocused.value_or(border.focused),
        .unfocused = rule.borderColorUnfocused.value_or(border.unfocused),
        .outer = rule.borderColorOuter.value_or(border.outer),
    };
    m_blurOptions = SurfaceBlurOptions{
        .ignoreAlpha = static_cast<float>(rule.blurIgnoreAlpha.value_or(0.4)),
        .enabled = rule.blur.value_or(false),
        .optimized = rule.blurOptimized,
        .clientRequests = rule.blurClientRequests,
        .requestIgnoreAlpha = static_cast<float>(rule.blurIgnoreAlpha.value_or(0.0)),
        .backdropEffect = rule.backdropEffect.value_or("") == kEffectOff ? "" : rule.backdropEffect.value_or(""),
    };
    m_popupBlurOptions = SurfaceBlurOptions{
        .ignoreAlpha = static_cast<float>(rule.blurIgnoreAlpha.value_or(0.4)),
        .enabled = rule.blurPopups.value_or(false),
        // A popup covers its own window, which the cached wallpaper blur never contains.
        .optimized = false,
        .clientRequests = rule.blurClientRequests,
        .requestIgnoreAlpha = static_cast<float>(rule.blurIgnoreAlpha.value_or(0.0)),
        .backdropEffect = m_blurOptions.backdropEffect,
    };
    const auto& appearance = config().appearance;
    const int borderWidth = rule.borderWidth.value_or(appearance.borderWidth);
    const int outerBorderWidth = rule.outerBorderWidth.value_or(appearance.outerBorderWidth);
    const int cornerRadius = rule.cornerRadius.value_or(appearance.cornerRadius);
    const bool changed = borderWidth != m_borderWidth
        || outerBorderWidth != m_outerBorderWidth
        || cornerRadius != m_cornerRadius
        || rule.shadow != m_ruleShadow;
    m_borderWidth = borderWidth;
    m_outerBorderWidth = outerBorderWidth;
    m_cornerRadius = cornerRadius;
    m_ruleShadow = rule.shadow;
    m_shadow.setEnabled(rule.shadow);
    return changed;
  }

  // Blur
  void ViewDecoration::updateBlur(
      wlr_scene_tree* tree, wlr_surface* surface, const wlr_box& nodeBox, const wlr_box& geometry,
      fx_corner_radii corners, const wlr_box* clip, float surfaceOpacity, float blurAlpha,
      const SurfaceBlurOptions& options, const ClientBlurRegion& clientBlur
  ) {
    m_blur.setAlpha(blurAlpha);
    m_blur.update(tree, surface, nodeBox, geometry, corners, clip, options, surfaceOpacity, nullptr, clientBlur);
  }

  void ViewDecoration::hideBlur() { m_blur.hide(); }

  // Shadow
  void ViewDecoration::createShadow(wlr_scene_tree* frame) {
    m_shadowContainer = wlr_scene_tree_create(frame);
    wlr_scene_node_lower_to_bottom(&m_shadowContainer->node);
  }

  void ViewDecoration::poolShadow(wlr_scene_tree* frame, wlr_scene_tree* pool, int x, int y, bool enabled) {
    if (m_shadowContainer == nullptr) {
      return;
    }
    if (pool == nullptr) {
      if (!m_shadowPooled) {
        return;
      }
      wlr_scene_node_reparent(&m_shadowContainer->node, frame);
      wlr_scene_node_lower_to_bottom(&m_shadowContainer->node);
      wlr_scene_node_set_position(&m_shadowContainer->node, 0, 0);
      wlr_scene_node_set_enabled(&m_shadowContainer->node, true);
      m_shadowPooled = false;
      return;
    }
    wlr_scene_node_reparent(&m_shadowContainer->node, pool);
    wlr_scene_node_set_position(&m_shadowContainer->node, x, y);
    wlr_scene_node_set_enabled(&m_shadowContainer->node, enabled);
    m_shadowPooled = true;
  }

  void ViewDecoration::setShadowPosition(int x, int y) {
    if (m_shadowPooled) {
      wlr_scene_node_set_position(&m_shadowContainer->node, x, y);
    }
  }

  void ViewDecoration::setShadowEnabled(bool enabled) {
    if (m_shadowPooled) {
      wlr_scene_node_set_enabled(&m_shadowContainer->node, enabled);
    }
  }

  bool ViewDecoration::setShadowFractionalTransform(double x, double y, double scaleX, double scaleY) {
    return m_shadowContainer == nullptr
        || wlr_scene_node_set_fractional_transform(
               &m_shadowContainer->node, m_shadowPooled ? x : 0.0, m_shadowPooled ? y : 0.0,
               m_shadowPooled ? scaleX : 1.0, m_shadowPooled ? scaleY : 1.0
        );
  }

  void ViewDecoration::updateShadow(
      int contentWidth, int contentHeight, int borderInset, int cornerRadius, const FrameExtension& extension
  ) {
    if (m_shadowContainer == nullptr) {
      return;
    }
    m_shadow.update(m_shadowContainer, contentWidth, contentHeight, borderInset, cornerRadius, extension);
  }

  void ViewDecoration::hideShadow() { m_shadow.hide(); }

  void ViewDecoration::setAlpha(float decorationAlpha, float blurAlpha) {
    m_shadow.setAlpha(decorationAlpha);
    m_blur.setAlpha(blurAlpha);
  }

  void ViewDecoration::hideEffects() {
    m_blur.hide();
    m_shadow.hide();
  }

} // namespace umbriel
