#include "scene/surface_shadow.h"

#include "config/config.h"

#include <algorithm>
extern "C" {
#include <umbrielfx/render/effect.h>
}
// clang-format off
#include <cstring> // IWYU pragma: keep
#include "wlr.h"
// clang-format on

namespace umbriel {

  void SurfaceShadow::update(
      wlr_scene_tree* parent, int contentWidth, int contentHeight, int borderTotal, int cornerRadius,
      const FrameExtension& extension
  ) {
    const auto& cfg = config().appearance.shadow;
    const auto& shadow = config().colors.shadow;
    const int sigma = cfg.softness;

    // Decorated box origin (in parent coords): (-borderTotal, -borderTotal)
    // Decorated box size: (contentWidth + 2*borderTotal, contentHeight + 2*borderTotal)
    const int decWidth = contentWidth + extension.left + extension.right + 2 * borderTotal;
    const int decHeight = contentHeight + extension.top + extension.bottom + 2 * borderTotal;

    const bool enabled = m_enabled.value_or(cfg.enabled);
    const bool want = enabled && shadow[3] > 0.0F && contentWidth > 0 && contentHeight > 0;
    if (!want) {
      if (m_node != nullptr) {
        wlr_scene_node_set_enabled(&m_node->node, false);
      }
      return;
    }

    // Lazy create: first time only.
    if (m_node == nullptr) {
      const float initColor[4] = {shadow[0], shadow[1], shadow[2], shadow[3] * m_alpha};
      m_node = wlr_scene_shadow_create(parent, 0, 0, 0, static_cast<float>(sigma), initColor);
      if (m_node == nullptr) {
        return;
      }
      wlr_scene_node_lower_to_bottom(&m_node->node);
    }

    // Node geometry: shadow extends sigma px beyond the decorated box on each side.
    int nodeWidth = decWidth + 2 * sigma;
    int nodeHeight = decHeight + 2 * sigma;
    int nodeX = -borderTotal - sigma + cfg.offsetX - extension.left;
    int nodeY = -borderTotal - sigma + cfg.offsetY - extension.top;

    // The content box anchors pixel alignment; the border outset is applied
    // in physical coordinates to match the border shader.
    wlr_box hole{
        .x = sigma - cfg.offsetX + borderTotal,
        .y = sigma - cfg.offsetY + borderTotal,
        .width = contentWidth + extension.left + extension.right,
        .height = contentHeight + extension.top + extension.bottom,
    };

    wlr_scene_node_set_position(&m_node->node, nodeX, nodeY);
    if (m_node->width != nodeWidth || m_node->height != nodeHeight) {
      wlr_scene_shadow_set_size(m_node, nodeWidth, nodeHeight);
    }

    // Sync parameters when changed.
    if (m_node->blur_sigma != static_cast<float>(sigma)) {
      wlr_scene_shadow_set_blur_sigma(m_node, static_cast<float>(sigma));
    }
    const float color[4] = {shadow[0], shadow[1], shadow[2], shadow[3] * m_alpha};
    if (std::memcmp(m_node->color, color, sizeof(m_node->color)) != 0) {
      wlr_scene_shadow_set_color(m_node, color);
    }
    if (m_node->corner_radius != cornerRadius) {
      wlr_scene_shadow_set_corner_radius(m_node, cornerRadius);
    }

    const fx_corner_radii corners = corner_radii_new(cornerRadius, cornerRadius, cornerRadius, cornerRadius);
    wlr_scene_shadow_set_clip_outset(m_node, borderTotal);
    wlr_scene_shadow_set_clipped_region(m_node, clipped_region{.area = hole, .corners = corners, .inside = false});

    wlr_scene_node_set_enabled(&m_node->node, true);
  }

  void SurfaceShadow::setEnabled(std::optional<bool> enabled) { m_enabled = enabled; }

  void SurfaceShadow::hide() {
    if (m_node != nullptr) {
      wlr_scene_node_set_enabled(&m_node->node, false);
    }
  }

  void SurfaceShadow::setAlpha(float alpha) {
    m_alpha = alpha;
    if (m_node != nullptr) {
      const auto& shadow = config().colors.shadow;
      const float color[4] = {shadow[0], shadow[1], shadow[2], shadow[3] * m_alpha};
      wlr_scene_shadow_set_color(m_node, color);
    }
  }

  void SurfaceShadow::reset() { m_node = nullptr; }

  void SurfaceShadow::setAnimationSource(wlr_scene_node* source) {
    if (m_node != nullptr) {
      wlr_scene_shadow_set_animation_source(m_node, source, config().colors.shadow.data());
    }
  }

  ShadowSnapshot SurfaceShadow::snapshot(wlr_scene_tree* parent, wlr_scene_node* source, bool inPool) const {
    if (m_node == nullptr || !m_node->node.enabled) {
      return {};
    }
    auto* tree = wlr_scene_tree_create(parent);
    if (tree == nullptr) {
      return {};
    }
    auto* node = wlr_scene_shadow_create(
        tree, m_node->width, m_node->height, m_node->corner_radius, m_node->blur_sigma, m_node->color
    );
    if (node == nullptr) {
      wlr_scene_node_destroy(&tree->node);
      return {};
    }
    wlr_scene_node_set_position(&tree->node, source->x, source->y);
    // The sibling shadow must retain the snapshot frame's effective presentation.
    if (!wlr_scene_node_copy_fractional_transform_for_snapshot(&tree->node, source)) {
      wlr_scene_node_destroy(&tree->node);
      return {};
    }
    if (inPool) {
      wlr_scene_node_lower_to_bottom(&tree->node);
    } else {
      wlr_scene_node_place_below(&tree->node, source);
    }
    wlr_scene_node_set_position(&node->node, m_node->node.x, m_node->node.y);
    wlr_scene_shadow_set_clipped_region(node, m_node->clipped_region);
    wlr_scene_shadow_set_clip_outset(node, m_node->clip_outset);
    wlr_scene_shadow_set_animation_source(node, source, config().colors.shadow.data());
    ShadowSnapshot result{
        .tree = tree,
        .node = node,
    };
    std::copy_n(m_node->color, 4, result.color.begin());
    return result;
  }
} // namespace umbriel
