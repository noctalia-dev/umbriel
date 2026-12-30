#pragma once

namespace umbriel {

  class FocusManager;
  class View;
  class ViewRegistry;
  class Workspace;

  // Where a workspace's focus goes when the window holding it leaves, is minimized, or comes back.
  class FocusMemory {
  public:
    FocusMemory(Workspace& workspace, const ViewRegistry& views, FocusManager& focus)
        : m_workspace(workspace), m_views(views), m_focus(focus) {}

    FocusMemory(const FocusMemory&) = delete;
    FocusMemory& operator=(const FocusMemory&) = delete;

    // The window that takes over from `view` once it is gone, or null when none can.
    View* successorOf(const View* view) const;

    // Moves focus from a window being minimized to `successor`, raising it only once the windows fading out above it
    // are gone.
    void handOver(View& successor);
    void finishHandOver();
    // The workspace's focus is about to become `view`.
    void focusing(const View* view, bool raise);

    // Minimize every floating window here that can be, remembering the focus. When none is left to hide, restore
    // every minimized window here, however it was minimized, and return focus to where it was.
    void toggleShowDesktop();
    // Drop a view that unmaps or leaves this workspace as the focus a show-desktop toggle restores.
    void forget(const View* view);

  private:
    Workspace& m_workspace;
    const ViewRegistry& m_views;
    FocusManager& m_focus;
    bool m_raisePending = false;
    // The focus the last show-desktop toggle hid, restored with the windows.
    View* m_shownDesktopFocus = nullptr;
  };

} // namespace umbriel
