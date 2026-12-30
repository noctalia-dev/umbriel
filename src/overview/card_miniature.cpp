#include "overview/card_miniature.h"

#include "overview/card.h"
#include "overview/preview_geometry.h"
#include "overview/preview_nodes.h"
#include "overview/window_mirror.h"
#include "view/view.h"
#include "wlr.h"

extern "C" {
#include <umbrielfx/render/effect.h>
}

namespace umbriel {

  CardMiniature::CardMiniature(wlr_scene_tree* parent, wlr_scene_node& window) : m_tree(wlr_scene_tree_create(parent)) {
    if (m_tree != nullptr) {
      m_content = wlr_scene_tree_create(m_tree);
      (void)umbrielfx_scene_node_share_capture_policy(&m_tree->node, &window);
      hide();
    }
  }

  CardMiniature::~CardMiniature() {
    if (m_tree != nullptr) {
      wlr_scene_node_destroy(&m_tree->node);
    }
  }

  void CardMiniature::moveTo(wlr_scene_tree* parent) {
    if (m_tree != nullptr) {
      wlr_scene_node_reparent(&m_tree->node, parent);
    }
  }

  void CardMiniature::raise() {
    if (m_tree != nullptr) {
      wlr_scene_node_raise_to_top(&m_tree->node);
    }
  }

  void CardMiniature::hide() {
    if (m_tree != nullptr) {
      wlr_scene_node_set_enabled(&m_tree->node, false);
    }
  }

  void CardMiniature::present(const OverviewCard& card, const Tile& tile, float dim) {
    if (m_content == nullptr) {
      return;
    }
    const View& view = card.view();
    const wlr_box& box = card.box();
    // A pinned window belongs to no single workspace; a minimized one or a hidden tab is not on show in it.
    if (view.placement().pinned()
        || view.presentationSuppressed()
        || !card.shown()
        || box.width <= 0
        || box.height <= 0
        || tile.output.width <= 0
        || tile.output.height <= 0) {
      hide();
      return;
    }
    // Use thumbnail-local physical pixels so the clip and every miniature share the same edge grid.
    const wlr_box thumb = roundedPreviewBox(
        {tile.thumb.x, tile.thumb.y, tile.thumb.width * tile.outputScale, tile.thumb.height * tile.outputScale}
    );
    wlr_scene_node_set_enabled(&m_tree->node, true);
    wlr_scene_node_set_position(&m_tree->node, thumb.x, thumb.y);
    presentPreviewNode(&m_tree->node, thumb, tile.thumb);
    const wlr_box clip{0, 0, thumb.width, thumb.height};
    wlr_scene_tree_set_clip(m_tree, &clip);
    // Map the entire card-local surface stack at once so adjacent surfaces and the shade share edges.
    const wlr_fbox world = view.motion().presentedBox();
    const double sx = static_cast<double>(thumb.width) / tile.output.width;
    const double sy = static_cast<double>(thumb.height) / tile.output.height;
    const wlr_fbox miniBox = alignPreviewBox(
        {}, {(world.x - tile.output.x) * sx, (world.y - tile.output.y) * sy, world.width * sx, world.height * sy}
    );
    const wlr_box local{static_cast<int>(miniBox.x), static_cast<int>(miniBox.y), box.width, box.height};
    wlr_scene_node_set_position(&m_content->node, local.x, local.y);
    presentPreviewNode(&m_content->node, local, miniBox);
    bool hasRootBuffer = false;
    for (const auto& entry : card.mirror().surfaces()) {
      wlr_scene_buffer* mini = entry->miniBuffer;
      if (mini == nullptr) {
        continue;
      }
      const wlr_scene_buffer* source = entry->buffer;
      const bool enabled = source != nullptr && source->node.enabled;
      wlr_scene_node_set_enabled(&mini->node, enabled);
      if (!enabled) {
        continue;
      }
      hasRootBuffer = hasRootBuffer || entry->isRoot;
      wlr_scene_node_set_position(&mini->node, source->node.x, source->node.y);
      wlr_scene_buffer_set_dest_size(mini, source->dst_width, source->dst_height);
      wlr_scene_buffer_set_source_box(mini, &source->src_box);
      const float opacity = entry->sourceBuffer != nullptr ? entry->sourceBuffer->opacity : 1.0F;
      wlr_scene_buffer_set_opacity(mini, tile.alpha * opacity);
    }
    updatePreviewShade(
        m_content, m_shade, box, corner_radii_all(0),
        hasRootBuffer ? dim * tile.alpha * view.opacity().effective() : 0.0F
    );
  }

} // namespace umbriel
