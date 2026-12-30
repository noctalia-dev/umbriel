#pragma once

#include <vector>

namespace umbriel {

  class PointerHold;
  class View;
  class Workspace;
  class WorkspaceSnapshots;
  class WorkspaceTrees;

  // One workspace's part in a slide between workspaces: its trees travel, clipped to the output, and the windows it
  // had on show stay visible although only one of the two workspaces is active.
  class SwitchTransition {
  public:
    SwitchTransition(
        Workspace& workspace, WorkspaceTrees& trees, WorkspaceSnapshots& snapshots, const PointerHold& hold
    )
        : m_workspace(workspace), m_trees(trees), m_snapshots(snapshots), m_hold(hold) {}

    SwitchTransition(const SwitchTransition&) = delete;
    SwitchTransition& operator=(const SwitchTransition&) = delete;

    bool active() const { return m_active; }
    double x() const { return m_x; }
    double y() const { return m_y; }

    void begin();
    void showViews();
    void setOffset(double x, double y);
    void end();
    void forget(const View* view) { std::erase(m_views, view); }

  private:
    Workspace& m_workspace;
    WorkspaceTrees& m_trees;
    WorkspaceSnapshots& m_snapshots;
    const PointerHold& m_hold;
    std::vector<View*> m_views;
    double m_x = 0.0;
    double m_y = 0.0;
    bool m_active = false;
  };

} // namespace umbriel
