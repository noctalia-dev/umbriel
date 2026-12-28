#include "server/scene_roots.h"

#include "wlr.h"

extern "C" {
#include <umbrielfx/render/effect.h>
}

namespace umbriel {

  SceneRoots::SceneRoots(wlr_scene* scene) : m_scene(scene) {
    for (wlr_scene_tree*& tree : m_trees) {
      tree = wlr_scene_tree_create(&scene->tree);
    }
    setEnabled(SceneRoot::OverviewBlur, false);
    setEnabled(SceneRoot::Overview, false);
    setEnabled(SceneRoot::Lock, false);
  }

  wlr_scene_tree* SceneRoots::shellLayer(uint32_t layer) const {
    switch (layer) {
    case ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND:
      return tree(SceneRoot::ShellBackground);
    case ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM:
      return tree(SceneRoot::ShellBottom);
    case ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY:
      return tree(SceneRoot::ShellOverlay);
    default:
      return tree(SceneRoot::ShellTop);
    }
  }

  void SceneRoots::setEnabled(SceneRoot root, bool enabled) const {
    wlr_scene_node_set_enabled(&tree(root)->node, enabled);
  }

  void SceneRoots::liftDragAbove(SceneRoot root) const {
    wlr_scene_node_place_above(&tree(SceneRoot::Drag)->node, &tree(root)->node);
  }

  void SceneRoots::settleDrag() const {
    wlr_scene_node_place_below(&tree(SceneRoot::Drag)->node, &tree(SceneRoot::DragIcon)->node);
  }

  void SceneRoots::liftPinnedAboveFullscreen() const {
    wlr_scene_node_place_above(&tree(SceneRoot::Pinned)->node, &tree(SceneRoot::Fullscreen)->node);
  }

  void SceneRoots::placeScratchpads(bool overFullscreen) const {
    wlr_scene_tree* below = tree(overFullscreen ? SceneRoot::Fullscreen : SceneRoot::Windows);
    wlr_scene_node_place_above(&tree(SceneRoot::Scratchpads)->node, &below->node);
    wlr_scene_node_place_above(&tree(SceneRoot::ScratchpadChrome)->node, &tree(SceneRoot::Scratchpads)->node);
  }

  void SceneRoots::liftScratchpadsAboveOverview() const {
    wlr_scene_node_place_above(&tree(SceneRoot::Scratchpads)->node, &tree(SceneRoot::Overview)->node);
  }

  void SceneRoots::raiseLock() const { wlr_scene_node_raise_to_top(&tree(SceneRoot::Lock)->node); }

  void SceneRoots::setEffectLight(bool present) {
    if (present && m_effectLight == nullptr) {
      // Ring illumination stays below panels and pinned content, above dragged windows.
      m_effectLight = wlr_scene_tree_create(&m_scene->tree);
      wlr_scene_node_place_above(&m_effectLight->node, &tree(SceneRoot::DragIcon)->node);
      wlr_scene_set_effect_light_layer(m_scene, m_effectLight);
    } else if (!present && m_effectLight != nullptr) {
      wlr_scene_set_effect_light_layer(m_scene, nullptr);
      wlr_scene_node_destroy(&m_effectLight->node);
      m_effectLight = nullptr;
    }
  }

} // namespace umbriel
