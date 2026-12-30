#pragma once

#include "workspace/workspace_handle.h"

#include <string>
#include <utility>
#include <wayland-server-core.h>

struct wlr_ext_workspace_v1_commit_event;

namespace umbriel {

  class FocusManager;

  // The ext-workspace global: hands out the handles clients see workspaces through, and carries out what clients ask
  // of them.
  class WorkspaceProtocol {
  public:
    WorkspaceProtocol(wl_display* display, FocusManager& focus);
    ~WorkspaceProtocol();

    WorkspaceProtocol(const WorkspaceProtocol&) = delete;
    WorkspaceProtocol& operator=(const WorkspaceProtocol&) = delete;

    WorkspaceHandle createHandle(std::string id) const { return {m_manager, std::move(id)}; }
    wlr_ext_workspace_manager_v1* manager() const { return m_manager; }

  private:
    static void onCommit(wl_listener* listener, void* data);
    void handleCommit(const wlr_ext_workspace_v1_commit_event& event);

    FocusManager& m_focus;
    wlr_ext_workspace_manager_v1* m_manager;
    wl_listener m_commit{};
  };

} // namespace umbriel
