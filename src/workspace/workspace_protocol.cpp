#include "workspace/workspace_protocol.h"

#include "focus/focus_manager.h"
#include "wlr.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"

namespace umbriel {

  namespace {
    // The workspace a request names, or null when it is on no output's list.
    Workspace* listedWorkspace(const wlr_ext_workspace_handle_v1* handle) {
      auto* workspace = handle != nullptr ? static_cast<Workspace*>(handle->data) : nullptr;
      return workspace != nullptr && workspace->group() != nullptr && workspace->group()->lists(*workspace) ? workspace
                                                                                                            : nullptr;
    }
  } // namespace

  WorkspaceProtocol::WorkspaceProtocol(wl_display* display, FocusManager& focus)
      : m_focus(focus), m_manager(wlr_ext_workspace_manager_v1_create(display, 1)) {
    m_commit.notify = onCommit;
    wl_signal_add(&m_manager->events.commit, &m_commit);
  }

  WorkspaceProtocol::~WorkspaceProtocol() { wl_list_remove(&m_commit.link); }

  void WorkspaceProtocol::onCommit(wl_listener* listener, void* data) {
    WorkspaceProtocol* self;
    self = wl_container_of(listener, self, m_commit);
    self->handleCommit(*static_cast<wlr_ext_workspace_v1_commit_event*>(data));
  }

  void WorkspaceProtocol::handleCommit(const wlr_ext_workspace_v1_commit_event& event) {
    wlr_ext_workspace_v1_request* request = nullptr;
    wl_list_for_each(request, event.requests, link) {
      switch (request->type) {
      case WLR_EXT_WORKSPACE_V1_REQUEST_CREATE_WORKSPACE: {
        const wlr_ext_workspace_group_handle_v1* handle = request->create_workspace.group;
        if (handle != nullptr && handle->data != nullptr) {
          static_cast<WorkspaceGroup*>(handle->data)->createWorkspace(request->create_workspace.name);
        }
        break;
      }
      case WLR_EXT_WORKSPACE_V1_REQUEST_ACTIVATE:
        if (Workspace* workspace = listedWorkspace(request->activate.workspace); workspace != nullptr) {
          workspace->group()->activate(workspace);
          m_focus.refocus(workspace->group()->output());
        }
        break;
      case WLR_EXT_WORKSPACE_V1_REQUEST_DEACTIVATE:
        if (Workspace* workspace = listedWorkspace(request->deactivate.workspace); workspace != nullptr) {
          workspace->group()->deactivate(workspace);
        }
        break;
      case WLR_EXT_WORKSPACE_V1_REQUEST_ASSIGN:
        // Workspaces stay bound to their output group.
      case WLR_EXT_WORKSPACE_V1_REQUEST_REMOVE:
        break;
      }
    }
  }

} // namespace umbriel
