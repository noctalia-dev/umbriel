#include "scene/update_batch.h"

#include "wlr.h"

namespace umbriel {

  SceneUpdateBatch::SceneUpdateBatch(wlr_scene* scene) : m_scene(scene) { umbrielfx_scene_begin_update_batch(m_scene); }

  SceneUpdateBatch::SceneUpdateBatch(const wlr_scene_node& node) {
    const wlr_scene_node* top = &node;
    while (top->parent != nullptr) {
      top = &top->parent->node;
    }
    wlr_scene_tree* tree = wlr_scene_tree_from_node(const_cast<wlr_scene_node*>(top));
    m_scene = wl_container_of(tree, m_scene, tree);
    umbrielfx_scene_begin_update_batch(m_scene);
  }

  SceneUpdateBatch::~SceneUpdateBatch() { umbrielfx_scene_end_update_batch(m_scene); }

} // namespace umbriel
