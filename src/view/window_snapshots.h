#pragma once

#include "scene/close_snapshots.h"

namespace umbriel {

  class CloseSnapshots;
  class Overview;
  class ScratchpadManager;
  class SessionState;
  class SurfaceColors;
  class View;
  class Workspace;

  // Frozen copies of a window that outlive it or cover it.
  class WindowSnapshots {
  public:
    WindowSnapshots(
        View& view, CloseSnapshots& closeSnapshots, const SessionState& session, ScratchpadManager& scratchpads,
        Overview& overview, SurfaceColors& colors
    );

    WindowSnapshots(const WindowSnapshots&) = delete;
    WindowSnapshots& operator=(const WindowSnapshots&) = delete;

    // A frozen copy of this view's content and border, held over it until its close snapshot is released. The live view
    // stays under it at the same box and keeps drawing its own shadow, so the copy takes none.
    [[nodiscard]] CloseSnapshotId captureHeld();
    // `resolvedWorkspace` is the workspace the closing window was drawn in, resolved before an attached dialog loses
    // its link; null falls back to this view's own.
    [[nodiscard]] CloseSnapshotId captureClosing(Workspace* resolvedWorkspace);

  private:
    // `withShadow` copies the shadow. `resolvedWorkspace` is the workspace the unmap resolved before an attached
    // dialog loses its link; null falls back to this view's own workspace.
    CloseSnapshotId capture(CloseSnapshotOverrides overrides, bool withShadow, Workspace* resolvedWorkspace = nullptr);

    View& m_view;
    CloseSnapshots& m_closeSnapshots;
    const SessionState& m_session;
    ScratchpadManager& m_scratchpads;
    Overview& m_overview;
    SurfaceColors& m_colors;
  };

} // namespace umbriel
