#include "view/shell_role.h"

#include "core/listener.h"
#include "core/state_events.h"
#include "view/view.h"
#include "wlr.h"

namespace umbriel {

  void ShellRole::connectSurface() {
    m_map.notify = onMap;
    wl_signal_add(&surface()->events.map, &m_map);
    m_unmap.notify = onUnmap;
    wl_signal_add(&surface()->events.unmap, &m_unmap);
  }

  void ShellRole::connect() {
    m_commit.notify = onCommit;
    wl_signal_add(&surface()->events.commit, &m_commit);
  }

  void ShellRole::unlink() {
    removeListener(m_map);
    removeListener(m_unmap);
    removeListener(m_commit);
  }

  void ShellRole::windowUnmapped() {
    if (m_windowedFullscreen && initialized()) {
      setWindowedFullscreen(false);
    }
    m_windowedFullscreen = false;
  }

  void ShellRole::windowsChanged() const { m_events.changed(StateEvent::Windows); }

  void ShellRole::onMap(wl_listener* listener, void* /*data*/) {
    ShellRole* self = wl_container_of(listener, self, m_map); // NOLINT(modernize-use-auto)
    self->m_view.handleMap();
  }

  void ShellRole::onUnmap(wl_listener* listener, void* /*data*/) {
    ShellRole* self = wl_container_of(listener, self, m_unmap); // NOLINT(modernize-use-auto)
    self->m_view.handleUnmap();
  }

  void ShellRole::onCommit(wl_listener* listener, void* /*data*/) {
    ShellRole* self = wl_container_of(listener, self, m_commit); // NOLINT(modernize-use-auto)
    self->m_view.icon().applyPending();
    self->m_view.handleCommit();
  }

} // namespace umbriel
