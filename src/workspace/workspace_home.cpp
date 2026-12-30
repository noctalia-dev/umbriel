#include "workspace/workspace_home.h"

#include "config/resolve_workspaces.h"
#include "config/store.h"

namespace umbriel {

  WorkspaceHome::OwnedIdentity::OwnedIdentity(const OutputIdentity& identity)
      : connector(identity.connector), make(identity.make), model(identity.model), serial(identity.serial) {}

  void WorkspaceHome::rememberPosition(const OutputIdentity& output, size_t index) {
    if (m_displacedFrom && m_rememberedOutput) {
      return;
    }
    m_rememberedOutput.emplace(output);
    m_rememberedIndex = index;
  }

  void WorkspaceHome::settle() {
    if (!m_displacedFrom) {
      m_rememberedOutput.reset();
    }
  }

  bool WorkspaceHome::captureBlocked(
      std::optional<std::string_view> name, size_t index, const std::optional<OutputIdentity>& output
  ) const {
    if (m_origin) {
      // A temporary refuge keeps the original workspace policy, just as it keeps the original layout.
      return m_origin->captureBlocked(config());
    }
    if (m_rememberedOutput && (!output || m_displacedFrom)) {
      const OutputIdentity remembered = m_rememberedOutput->view();
      return resolveWorkspaceCaptureBlocked(config(), name, m_rememberedIndex, &remembered);
    }
    return resolveWorkspaceCaptureBlocked(config(), name, index, output ? &*output : nullptr);
  }

} // namespace umbriel
