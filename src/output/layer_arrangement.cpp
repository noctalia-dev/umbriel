#include "output/layer_arrangement.h"

#include "layer/layer_surface.h"
#include "scene/node.h"
#include "wlr.h"

namespace umbriel {

  namespace {
    void arrangeLayer(const wlr_scene_tree& tree, const wlr_box& area, wlr_box& usable, bool exclusive) {
      wlr_scene_node* node = nullptr;
      wl_list_for_each(node, &tree.children, link) {
        SceneNode* sceneNode = sceneNodeFrom(node->data);
        if (sceneNode == nullptr || sceneNode->kind != SceneNodeKind::LayerSurface) {
          continue;
        }
        auto* layerSurface = static_cast<LayerSurface*>(sceneNode);
        if (layerSurface->scene() == nullptr) {
          continue;
        }
        wlr_layer_surface_v1* surface = layerSurface->layerSurface();
        if (surface == nullptr || !surface->initialized) {
          continue;
        }
        // Only exclusive_zone > 0 participates in the exclusive pass.
        if ((surface->current.exclusive_zone > 0) != exclusive) {
          continue;
        }
        wlr_scene_layer_surface_v1_configure(layerSurface->scene(), &area, &usable);
        layerSurface->syncBackdrop(true);
      }
    }
  } // namespace

  wlr_box arrangeLayerSurfaces(std::span<wlr_scene_tree* const> layers, const wlr_box& area) {
    // Exclusive first, overlay down to background so higher layers win the zone.
    static constexpr uint32_t kExclusiveOrder[] = {
        ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
        ZWLR_LAYER_SHELL_V1_LAYER_TOP,
        ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM,
        ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND,
    };
    wlr_box usable = area;
    for (const bool exclusive : {true, false}) {
      for (const uint32_t layer : kExclusiveOrder) {
        arrangeLayer(*layers[layer], area, usable, exclusive);
      }
    }
    return usable;
  }

} // namespace umbriel
