#include "layer/material/backing.h"

#include "config/config.h"
#include "layer/material/mask.h"
#include "layer/material/region.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace umbriel::shellMaterial {
  namespace {
    bool samePanel(const Material& a, const Material& b) {
      return a.panel_start == b.panel_start
          && a.panel_end == b.panel_end
          && a.depth == b.depth
          && a.panel_radius == b.panel_radius;
    }

    void fitCanvas(Material& m, const Canvas& canvas) {
      const auto& blur = config().appearance.blur;
      m.blur = m.blur && blur.enabled && blur.clientRequests && m.tint[3] < 1;
      m.frame = std::min(m.frame, 0.5F * static_cast<float>(std::min(canvas.width, canvas.height)));
    }
  } // namespace

  Backing::Backing() = default;
  Backing::~Backing() { hide(); }

  void Backing::onNodeDestroy(wl_listener* listener, void* /*data*/) {
    Backing* self;
    self = wl_container_of(listener, self, m_nodeDestroy);
    wl_list_remove(&listener->link);
    self->m_node = nullptr;
    self->m_mask.reset();
  }

  void Backing::hide() {
    if (m_node != nullptr) {
      wlr_scene_node_destroy(&m_node->node);
    }
  }

  bool Backing::ensureNode(wlr_scene_tree* tree) {
    if (m_node != nullptr) {
      return true;
    }
    // Publish only after the material, clip and size agree.
    m_node = wlr_scene_blur_create(tree, 0, 0);
    if (m_node == nullptr) {
      return false;
    }
    wlr_scene_node_set_enabled(&m_node->node, false);
    m_nodeDestroy.notify = onNodeDestroy;
    wl_signal_add(&m_node->node.events.destroy, &m_nodeDestroy);
    wlr_scene_node_lower_to_bottom(&m_node->node);
    return true;
  }

  bool Backing::place(wlr_scene_tree* tree, float opacity) {
    if (!ensureNode(tree)) {
      return false;
    }
    wlr_scene_blur_set_alpha(m_node, opacity);
    wlr_scene_node_set_position(&m_node->node, -tree->node.x, -tree->node.y);
    return true;
  }

  bool Backing::publish(const Canvas& canvas, const Material& material, const Region& clip, const Region& damage) {
    damage.damage(canvas.output);
    wlr_scene_blur_set_shell_material(m_node, &material);
    if (!wlr_scene_node_set_clip_region(&m_node->node, &clip.pixels())) {
      hide();
      return false;
    }
    wlr_scene_blur_set_size(m_node, canvas.width, canvas.height);
    wlr_scene_node_set_enabled(&m_node->node, true);
    return true;
  }

  bool Backing::show(const Canvas& canvas, wlr_scene_tree* tree, Material material, float opacity) {
    fitCanvas(material, canvas);
    if (m_mask != nullptr) {
      hide();
    }
    if (!place(tree, opacity)) {
      return false;
    }
    const auto& old = m_node->shell;
    const bool panelOnly = m_node->has_shell_material && sameBody(old, material);
    if (panelOnly && m_node->width == canvas.width && m_node->height == canvas.height && samePanel(old, material)) {
      return true;
    }
    Region clip(canvas.width, canvas.height);
    clip.include(material);
    Region damage(canvas.width, canvas.height);
    if (panelOnly) {
      damage.includePanel(old);
      damage.includePanel(material);
    } else if (m_node->has_shell_material) {
      damage.include(old);
      damage.include(material);
    }
    return publish(canvas, material, clip, damage);
  }

  bool Backing::showOutline(
      const Canvas& canvas, wlr_scene_tree* tree, Material material, float opacity, const Outline& outline,
      const Region& clip
  ) {
    fitCanvas(material, canvas);
    if (!place(tree, opacity)) {
      return false;
    }
    const auto& old = m_node->shell;
    const bool tilesOnly = m_node->has_shell_material && sameBody(old, material) && old.tile_count > 0;
    if (m_mask == nullptr) {
      m_mask = std::make_unique<OutlineMask>();
    }
    Region damage(canvas.width, canvas.height);
    if (!m_mask->update(canvas.output->output, outline, clip.pixels(), material, damage.pixels())) {
      hide();
      return false;
    }
    if (tilesOnly) {
      damage.intersect(clip);
    } else {
      damage.assign(clip);
    }
    return publish(canvas, material, clip, damage);
  }

  bool Backing::showPopupShadow(wlr_scene_tree* tree, Material material, const wlr_box& geometry) {
    const int padX = static_cast<int>(std::ceil(padding(material, material.shadow_x)));
    const int padY = static_cast<int>(std::ceil(padding(material, material.shadow_y)));
    if (geometry.width <= 0
        || geometry.height <= 0
        || geometry.width > std::numeric_limits<int>::max() - 2 * padX
        || geometry.height > std::numeric_limits<int>::max() - 2 * padY) {
      hide();
      return true;
    }
    if (!ensureNode(tree)) {
      return false;
    }
    material.x = static_cast<float>(padX);
    material.y = static_cast<float>(padY);
    material.width = static_cast<float>(geometry.width);
    material.height = static_cast<float>(geometry.height);
    material.reveal = material.height + material.y;
    wlr_scene_blur_set_alpha(m_node, 1.0F);
    if (!m_node->has_shell_material || !sameBody(m_node->shell, material)) {
      wlr_scene_node_set_enabled(&m_node->node, false);
      wlr_scene_blur_set_shell_material(m_node, &material);
      wlr_scene_node_set_position(&m_node->node, -padX, -padY);
      wlr_scene_blur_set_size(m_node, geometry.width + 2 * padX, geometry.height + 2 * padY);
      wlr_scene_node_set_enabled(&m_node->node, true);
    }
    return true;
  }

} // namespace umbriel::shellMaterial
