#include "workspace/workspace_handle.h"

#include "wlr.h"

#include <cstdint>
#include <utility>

namespace umbriel {

  WorkspaceGroupHandle::WorkspaceGroupHandle(wlr_ext_workspace_manager_v1* manager, WorkspaceGroup& group)
      : m_handle(wlr_ext_workspace_group_handle_v1_create(
            manager, EXT_WORKSPACE_GROUP_HANDLE_V1_GROUP_CAPABILITIES_CREATE_WORKSPACE
        )) {
    m_handle->data = &group;
  }

  WorkspaceGroupHandle::~WorkspaceGroupHandle() {
    m_handle->data = nullptr;
    wlr_ext_workspace_group_handle_v1_destroy(m_handle);
  }

  void WorkspaceGroupHandle::enter(wlr_output* output) {
    wlr_ext_workspace_group_handle_v1_output_enter(m_handle, output);
  }

  void WorkspaceGroupHandle::leave(wlr_output* output) {
    wlr_ext_workspace_group_handle_v1_output_leave(m_handle, output);
  }

  WorkspaceHandle::WorkspaceHandle(wlr_ext_workspace_manager_v1* manager, std::string id)
      : m_id(std::move(id)), m_handle(wlr_ext_workspace_handle_v1_create(
                                 manager, m_id.c_str(),
                                 EXT_WORKSPACE_HANDLE_V1_WORKSPACE_CAPABILITIES_ACTIVATE
                                     | EXT_WORKSPACE_HANDLE_V1_WORKSPACE_CAPABILITIES_DEACTIVATE
                             )) {}

  WorkspaceHandle::WorkspaceHandle(WorkspaceHandle&& other) noexcept
      : m_id(std::move(other.m_id)), m_handle(std::exchange(other.m_handle, nullptr)) {}

  WorkspaceHandle::~WorkspaceHandle() {
    if (m_handle != nullptr) {
      m_handle->data = nullptr;
      wlr_ext_workspace_handle_v1_destroy(m_handle);
    }
  }

  void WorkspaceHandle::represent(Workspace& workspace) {
    if (m_handle != nullptr) {
      m_handle->data = &workspace;
    }
  }

  void WorkspaceHandle::setName(const std::string& name) {
    if (m_handle != nullptr) {
      wlr_ext_workspace_handle_v1_set_name(m_handle, name.c_str());
    }
  }

  void WorkspaceHandle::setIndex(size_t index) {
    if (m_handle != nullptr) {
      const uint32_t coords[1] = {static_cast<uint32_t>(index)};
      wlr_ext_workspace_handle_v1_set_coordinates(m_handle, coords, 1);
    }
  }

  void WorkspaceHandle::setActive(bool active) {
    if (m_handle != nullptr) {
      wlr_ext_workspace_handle_v1_set_active(m_handle, active);
    }
  }

  void WorkspaceHandle::setUrgent(bool urgent) {
    if (m_handle != nullptr) {
      wlr_ext_workspace_handle_v1_set_urgent(m_handle, urgent);
    }
  }

  void WorkspaceHandle::setGroup(const WorkspaceGroupHandle* group) {
    if (m_handle != nullptr) {
      wlr_ext_workspace_handle_v1_set_group(m_handle, group != nullptr ? group->wlr() : nullptr);
      wlr_ext_workspace_handle_v1_set_hidden(m_handle, group == nullptr);
    }
  }

} // namespace umbriel
