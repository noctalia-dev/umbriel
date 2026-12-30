#include "workspace/workspace_trees.h"

#include "view/view.h"
#include "wlr.h"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace umbriel {

  namespace {
    // Sibling indices from the scene root down to `node`: comparing two paths compares where the scene draws them.
    std::vector<size_t> scenePath(wlr_scene_node* node) {
      std::vector<size_t> path;
      for (; node->parent != nullptr; node = &node->parent->node) {
        size_t index = 0;
        wlr_scene_node* sibling = nullptr;
        wl_list_for_each(sibling, &node->parent->children, link) {
          if (sibling == node) {
            break;
          }
          ++index;
        }
        path.push_back(index);
      }
      std::ranges::reverse(path);
      return path;
    }
  } // namespace

  WorkspaceTrees::WorkspaceTrees(wlr_scene_tree* windowRoot, wlr_scene_tree* fullscreenRoot)
      : m_windows(wlr_scene_tree_create(windowRoot)), m_tileShadows(wlr_scene_tree_create(m_windows)),
        m_tiles(wlr_scene_tree_create(m_windows)), m_tileSnapshots(wlr_scene_tree_create(m_windows)),
        m_floating(wlr_scene_tree_create(m_windows)), m_fullscreen(wlr_scene_tree_create(fullscreenRoot)) {}

  WorkspaceTrees::~WorkspaceTrees() {
    wlr_scene_node_destroy(&m_windows->node);
    wlr_scene_node_destroy(&m_fullscreen->node);
  }

  void WorkspaceTrees::moveTo(wlr_scene_tree* windowRoot, wlr_scene_tree* fullscreenRoot) {
    wlr_scene_node_reparent(&m_windows->node, windowRoot);
    wlr_scene_node_reparent(&m_fullscreen->node, fullscreenRoot);
  }

  void WorkspaceTrees::setEnabled(bool enabled) {
    wlr_scene_node_set_enabled(&m_windows->node, enabled);
    wlr_scene_node_set_enabled(&m_fullscreen->node, enabled);
  }

  void WorkspaceTrees::setClip(const wlr_box* clip) {
    wlr_scene_tree_set_clip(m_windows, clip);
    wlr_scene_tree_set_clip(m_fullscreen, clip);
  }

  void WorkspaceTrees::translate(double x, double y) {
    wlr_scene_node_set_fractional_translation(&m_windows->node, x, y);
    wlr_scene_node_set_fractional_translation(&m_fullscreen->node, x, y);
  }

  bool WorkspaceTrees::floatingAmongFullscreen() const { return m_floating->node.parent == m_fullscreen; }

  void WorkspaceTrees::setFloatingAmongFullscreen(bool among) {
    if (among != floatingAmongFullscreen()) {
      // Both workspace roots carry the same slide offset and output clip.
      wlr_scene_node_reparent(&m_floating->node, among ? m_fullscreen : m_windows);
    }
  }

  void WorkspaceTrees::raiseFloating() { wlr_scene_node_raise_to_top(&m_floating->node); }

  std::vector<View*> drawOrder(std::span<View* const> views) {
    std::vector<std::pair<std::vector<size_t>, View*>> keyed;
    keyed.reserve(views.size());
    for (View* view : views) {
      keyed.emplace_back(scenePath(&view->sceneTree()->node), view);
    }
    std::ranges::sort(keyed, {}, &std::pair<std::vector<size_t>, View*>::first);
    std::vector<View*> order;
    order.reserve(keyed.size());
    for (const auto& entry : keyed) {
      order.push_back(entry.second);
    }
    return order;
  }

} // namespace umbriel
