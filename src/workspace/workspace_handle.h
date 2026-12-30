#pragma once

#include <cstddef>
#include <string>
#include <utility>

struct wlr_ext_workspace_group_handle_v1;
struct wlr_ext_workspace_handle_v1;
struct wlr_ext_workspace_manager_v1;
struct wlr_output;

namespace umbriel {

  class Workspace;
  class WorkspaceGroup;

  // An output's workspaces as ext-workspace clients see them.
  class WorkspaceGroupHandle {
  public:
    WorkspaceGroupHandle(wlr_ext_workspace_manager_v1* manager, WorkspaceGroup& group);
    ~WorkspaceGroupHandle();

    WorkspaceGroupHandle(const WorkspaceGroupHandle&) = delete;
    WorkspaceGroupHandle& operator=(const WorkspaceGroupHandle&) = delete;

    wlr_ext_workspace_group_handle_v1* wlr() const { return m_handle; }
    void enter(wlr_output* output);
    void leave(wlr_output* output);

  private:
    wlr_ext_workspace_group_handle_v1* m_handle;
  };

  // A workspace's session-wide id, and the workspace as ext-workspace clients see it under that id. A scratchpad's
  // workspace has an id alone: clients never learn of it.
  class WorkspaceHandle {
  public:
    explicit WorkspaceHandle(std::string id) : m_id(std::move(id)) {}
    // Capabilities are fixed at creation, so a workspace parked without an output already gets those it needs once
    // attached.
    WorkspaceHandle(wlr_ext_workspace_manager_v1* manager, std::string id);
    WorkspaceHandle(WorkspaceHandle&& other) noexcept;
    WorkspaceHandle& operator=(WorkspaceHandle&&) = delete;
    ~WorkspaceHandle();

    // "ws-1", "ws-2", ..., never encoding an output name. The IPC surface uses the same one.
    const std::string& id() const { return m_id; }
    // The workspace client requests on this handle are for.
    void represent(Workspace& workspace);

    void setName(const std::string& name);
    void setIndex(size_t index);
    void setActive(bool active);
    void setUrgent(bool urgent);
    // Lists the workspace on `group`'s output, or takes it off every output with null.
    void setGroup(const WorkspaceGroupHandle* group);

  private:
    std::string m_id;
    wlr_ext_workspace_handle_v1* m_handle = nullptr;
  };

} // namespace umbriel
