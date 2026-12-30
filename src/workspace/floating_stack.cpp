#include "workspace/floating_stack.h"

#include "layout/layout.h"
#include "view/view.h"
#include "workspace/workspace.h"
#include "workspace/workspace_trees.h"

#include <algorithm>

namespace umbriel {

  bool FloatingStack::layerRaised() const { return m_trees.floatingAmongFullscreen(); }

  bool FloatingStack::lifts(const View* view) const {
    if (view != m_workspace.focusedView() || !view->placement().tiled() || view->role().scheduledFullscreen()) {
      return false;
    }
    if (std::ranges::any_of(m_workspace.allViews(), [](const View* member) {
          return member->mapped()
              && member->placement().floating()
              && !member->placement().pinned()
              && member->role().scheduledFullscreen();
        })) {
      return true;
    }
    if (m_workspace.layoutMode() != LayoutMode::Scrolling) {
      return false;
    }
    const int column = m_workspace.layout().columnOf(view);
    return column >= 0
        && std::ranges::any_of(
               m_workspace.layout().columns()[static_cast<size_t>(column)].views,
               [](const View* member) { return member->mapped() && member->role().scheduledFullscreen(); }
        );
  }

  void FloatingStack::focusChanged(View* view, bool raise, bool settleLayers) {
    if (view == nullptr) {
      m_layerActive = false;
    } else if (!view->placement().pinned()) {
      if (view->placement().floating() && !view->role().scheduledFullscreen()) {
        m_layerActive = true;
      } else if (settleLayers) {
        m_layerActive = false;
      }
    }
    if (!raise) {
      // Focus without raise must not reorder the scene, but the floating layer still follows the layer state above, or
      // a hover would hide floats a fullscreen window is sitting under.
      syncLayer();
      raiseLayer();
      return;
    }
    if (view != nullptr && view->placement().floating()) {
      std::erase(m_order, view);
      m_order.push_back(view);
    }
    restack();
  }

  void FloatingStack::sync(View* view) {
    if (view == nullptr || view->workspace() != &m_workspace) {
      return;
    }
    if (view == m_workspace.focusedView() && !view->placement().pinned()) {
      m_layerActive = view->placement().floating() && !view->role().scheduledFullscreen();
    }
    if (!view->placement().floating()) {
      std::erase(m_order, view);
    } else if (!std::ranges::contains(m_order, view)) {
      m_order.push_back(view);
    }
    restack();
  }

  void FloatingStack::forget(const View* view) { std::erase(m_order, view); }

  void FloatingStack::syncLayer() {
    if (m_layerActive && std::ranges::none_of(m_workspace.allViews(), [](const View* view) {
          return view->mapped()
              && view->placement().floating()
              && !view->placement().pinned()
              && !view->role().scheduledFullscreen();
        })) {
      // A hover may leave the floating layer raised after tiled focus returns. Once it empties, a later arrival
      // must establish floating focus itself rather than inherit the previous floating episode.
      m_layerActive = false;
    }
    m_trees.setFloatingAmongFullscreen(
        m_layerActive && std::ranges::any_of(m_workspace.allViews(), [](const View* view) {
          return view->mapped() && !view->placement().pinned() && view->role().scheduledFullscreen();
        })
    );
  }

  void FloatingStack::raiseLayer() {
    if (layerRaised()) {
      m_trees.raiseFloating();
    }
  }

  void FloatingStack::restack() {
    syncLayer();
    std::vector<View*> raised;
    for (View* view : m_order) {
      if (view->workspace() == &m_workspace && view->placement().floating()) {
        raised.push_back(view);
      }
    }
    if (View* focused = m_workspace.focusedView(); focused != nullptr && lifts(focused)) {
      raised.push_back(focused);
    }
    SceneStacking::raiseInOrder(raised);
    raiseLayer();
  }

} // namespace umbriel
