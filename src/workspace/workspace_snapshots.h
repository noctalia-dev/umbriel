#pragma once

#include "core/close_snapshot_id.h"

#include <vector>

extern "C" {
#include <wlr/util/box.h>
}

namespace umbriel {

  class CloseSnapshots;
  class SceneRoots;
  class ScratchpadManager;
  class Workspace;
  class WorkspaceTrees;

  // The frozen copies of windows that closed on a workspace, or wait for their clients to redraw. They follow the
  // workspace's visibility and slides, or its pad's fade.
  class WorkspaceSnapshots {
  public:
    WorkspaceSnapshots(
        const Workspace& workspace, const WorkspaceTrees& trees, CloseSnapshots& snapshots, const SceneRoots& roots,
        const ScratchpadManager& scratchpads
    )
        : m_workspace(workspace), m_trees(trees), m_snapshots(snapshots), m_roots(roots), m_scratchpads(scratchpads) {}

    WorkspaceSnapshots(const WorkspaceSnapshots&) = delete;
    WorkspaceSnapshots& operator=(const WorkspaceSnapshots&) = delete;

    // Own a view's close snapshot so it follows workspace visibility and translation: the workspace translates the
    // snapshot with its slides and hides it while the workspace is not showing. A scratchpad workspace is always
    // active, so its snapshots instead follow the pad's own visibility fade.
    // `tiled`: the snapshot is of a window in this workspace's tiled layer, so it fades in place under the floating
    // layer instead of over every window.
    void track(CloseSnapshotId id, const wlr_box& outputBox, bool tiled);
    void sync();
    // Hides every snapshot and lets go of it, for a workspace leaving its output.
    void discard();

    // Keeps a closed tile's held snapshot until the tiles filling its space have redrawn at their new sizes.
    void hold(CloseSnapshotId id);
    void releaseHeld();

  private:
    struct Tracked {
      CloseSnapshotId id = kInvalidCloseSnapshot;
      wlr_box canvas{};
      bool inTree = false; // under the workspace's trees, so it already follows the workspace slide
      double capturedSlideX = 0.0;
      double capturedSlideY = 0.0;
    };

    const Workspace& m_workspace;
    const WorkspaceTrees& m_trees;
    CloseSnapshots& m_snapshots;
    const SceneRoots& m_roots;
    const ScratchpadManager& m_scratchpads;
    std::vector<Tracked> m_tracked;
    std::vector<CloseSnapshotId> m_held;
  };

} // namespace umbriel
