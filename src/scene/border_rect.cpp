#include "scene/border_rect.h"

#include "scene/color.h"

extern "C" {
#include <umbrielfx/render/effect.h>
#include <umbrielfx/types/fx/clipped_region.h>
}

// clang-format off
#include "wlr.h"
// clang-format on

namespace umbriel {
  namespace {
    constexpr float kCornerMaskShade = 0.5F;
  } // namespace

  void cornerMaskColor(const std::array<float, 4>& unfocused, float alpha, float out[4]) {
    const std::array<float, 4> shaded{
        unfocused[0] * kCornerMaskShade,
        unfocused[1] * kCornerMaskShade,
        unfocused[2] * kCornerMaskShade,
        unfocused[3],
    };
    premultiplied(out, shaded, alpha);
  }

  bool applyCornerMaskGeometry(
      wlr_scene_rect* mask, int contentWidth, int contentHeight, const ChromeFrame& frame, int cornerRadius,
      int totalBorder, std::uint32_t attachedEdges, bool visible
  ) {
    if (mask == nullptr) {
      return false;
    }

    const FrameExtension ext = frame.borderExtension();
    const int framedWidth = contentWidth + ext.left + ext.right;
    const int framedHeight = contentHeight + ext.top + ext.bottom;
    const bool showMask =
        visible && attachedEdges != WLR_EDGE_NONE && cornerRadius > 0 && framedWidth > 0 && framedHeight > 0;
    wlr_scene_node_set_enabled(&mask->node, showMask);
    if (!showMask) {
      return false;
    }

    const int width = framedWidth + 2 * totalBorder;
    const int height = framedHeight + 2 * totalBorder;
    wlr_scene_node_set_position(&mask->node, -ext.left - totalBorder, -ext.top - totalBorder);
    wlr_scene_rect_set_size(mask, width, height);
    const int topLeft = (attachedEdges & (WLR_EDGE_TOP | WLR_EDGE_LEFT)) != 0 ? 0 : cornerRadius;
    const int topRight = (attachedEdges & (WLR_EDGE_TOP | WLR_EDGE_RIGHT)) != 0 ? 0 : cornerRadius;
    const int bottomRight = (attachedEdges & (WLR_EDGE_BOTTOM | WLR_EDGE_RIGHT)) != 0 ? 0 : cornerRadius;
    const int bottomLeft = (attachedEdges & (WLR_EDGE_BOTTOM | WLR_EDGE_LEFT)) != 0 ? 0 : cornerRadius;
    wlr_scene_rect_set_corner_radii(mask, corner_radii_new(topLeft, topRight, bottomRight, bottomLeft));
    // Punch out the rounded outer contour so the mask only fills the concave corner wedges and never tints
    // translucent or blurred window interiors.
    wlr_scene_rect_set_clipped_region(
        mask,
        clipped_region{
            .area = {0, 0, width, height},
            .corners = corner_radii_new(cornerRadius, cornerRadius, cornerRadius, cornerRadius),
            .inside = false,
        }
    );
    return true;
  }

  void applyBorderGeometry(wlr_scene_border* border, const BorderRing& ring, int innerWidth, int outerWidth) {
    if (border == nullptr) {
      return;
    }

    wlr_scene_node_set_position(&border->node, ring.box.x, ring.box.y);
    wlr_scene_border_set_geometry(
        border, ring.box.width, ring.box.height, innerWidth, outerWidth,
        clipped_region{.area = ring.hole, .corners = ring.inner, .inside = false}, ring.seam, ring.outer
    );
  }

  void snapshotBorder(
      wlr_scene_tree* snapshot, const wlr_scene_border& border, int x, int y, wlr_scene_node* effect,
      BorderSnapshot ring, float opacity, std::vector<BorderSnapshot>& out
  ) {
    wlr_scene_border* copy = wlr_scene_border_create(snapshot, border.inner_color, border.outer_color);
    if (copy == nullptr) {
      return;
    }
    wlr_scene_border_set_geometry(
        copy, border.width, border.height, border.inner_width, border.outer_width, border.clipped_region,
        border.seam_corners, border.outer_corners
    );
    wlr_scene_node_set_position(&copy->node, x, y);
    if (effect != nullptr) {
      wlr_scene_node_copy_animations_for_snapshot(&copy->node, effect);
    }
    ring.node = copy;
    ring.innerColor[3] *= opacity;
    ring.outerColor[3] *= opacity;
    out.push_back(ring);
  }

} // namespace umbriel
