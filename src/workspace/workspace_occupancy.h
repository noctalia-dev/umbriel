#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace umbriel {

  class View;
  class Workspace;

  // Who shares a workspace with whom, which `match.is_alone` and `match.is_only_window` ask.
  class WorkspaceOccupancy {
  public:
    explicit WorkspaceOccupancy(const Workspace& workspace) : m_workspace(workspace) {}

    WorkspaceOccupancy(const WorkspaceOccupancy&) = delete;
    WorkspaceOccupancy& operator=(const WorkspaceOccupancy&) = delete;

    // Whether the workspace holds a mapped window of its own. Pinned windows belong to the output and only ride along
    // with its active workspace, so they never make a workspace occupied. Pruning must not rely on it, or a workspace
    // holding a pinned window could be destroyed.
    bool occupied() const;
    // True when no tiled window other than `view` is in the layout: `view` is the only tiled window, or would be the
    // only one once it attaches. The opening path needs that second form, before the view is in the layout.
    bool onlyTile(const View* view) const;
    // True when `view` is alone in its layout: a member of the sole scrolling column, or the only tiled window in
    // master and dwindle. A floating window never is.
    bool aloneInLayout(const View* view) const;
    // The opening form of aloneInLayout. An empty layout leaves the view in its own new column; otherwise only a
    // named scrolling column can join the existing one.
    bool wouldBeAlone(const View* view, std::string_view namedScrollingColumn, std::optional<int> order) const;
    // True when `view` is the only window sharing this workspace: no other tile and no other float. A pinned or
    // scratchpad window neither holds the workspace nor takes it.
    bool onlyWindow(const View* view) const;

    // Tells every window whether it is alone, and whether it is the workspace's only window, when an answer changed.
    void refreshRules();
    // Drops the cached holder, so a replacement window is still noticed as new.
    void forget(const View* view);

  private:
    const Workspace& m_workspace;
    // The last state each question was answered in, so the answers are only recomputed when they changed.
    std::vector<View*> m_lastAlone;
    size_t m_lastWindowCount = 0;
    View* m_lastOnlyWindow = nullptr;
    uint64_t m_lastGeneration = 0;
    bool m_refreshing = false;
  };

} // namespace umbriel
