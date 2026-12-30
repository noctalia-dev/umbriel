#pragma once

#include <vector>

namespace umbriel {

  class View;
  class Workspace;
  class WorkspaceTrees;

  // The order of a workspace's floating windows, and where they stand against its fullscreen ones.
  class FloatingStack {
  public:
    FloatingStack(const Workspace& workspace, WorkspaceTrees& trees) : m_workspace(workspace), m_trees(trees) {}

    FloatingStack(const FloatingStack&) = delete;
    FloatingStack& operator=(const FloatingStack&) = delete;

    // Floating frames from back to front, matching their workspace stacking order.
    const std::vector<View*>& order() const { return m_order; }
    bool layerRaised() const;
    // Whether the focused tile `view` is drawn above floating fullscreen windows and, in scrolling, fullscreen in its
    // column.
    bool lifts(const View* view) const;

    // `raise` moves the focused view to the top and restacks; a hover that only focuses passes false and leaves the
    // visual order alone. `settleLayers` decides whether focusing a tiled window settles the floating layer back below
    // fullscreen; hover and maintenance focus pass false to preserve it.
    void focusChanged(View* view, bool raise, bool settleLayers);
    // `view` started or stopped floating, or entered or left fullscreen.
    void sync(View* view);
    void forget(const View* view);
    void restack();
    void raiseLayer();

  private:
    void syncLayer();

    const Workspace& m_workspace;
    WorkspaceTrees& m_trees;
    std::vector<View*> m_order;
    bool m_layerActive = false;
  };

} // namespace umbriel
