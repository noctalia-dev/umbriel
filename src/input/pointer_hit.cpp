#include "input/pointer_hit.h"

#include "core/listener.h"
#include "core/session_state.h"
#include "wlr.h"

namespace umbriel {

  PointerHit::PointerHit(wlr_scene* scene, const SessionState& session) : m_session(session) {
    // Without the watch, no hit test can be known to be current: every lookup walks the scene.
    m_update.notify = onUpdate;
    if (!wlr_scene_node_add_update_listener(&scene->tree.node, &m_update)) {
      m_update.link.next = nullptr;
    }
    m_input.notify = onInput;
    if (!wlr_scene_node_add_input_listener(&scene->tree.node, &m_input)) {
      m_input.link.next = nullptr;
    }
  }

  PointerHit::~PointerHit() {
    removeListener(m_update);
    removeListener(m_input);
  }

  void PointerHit::onUpdate(wl_listener* listener, void* /*data*/) {
    PointerHit* self;
    self = wl_container_of(listener, self, m_update);
    ++self->m_sceneUpdates;
  }

  void PointerHit::onInput(wl_listener* listener, void* /*data*/) {
    PointerHit* self;
    self = wl_container_of(listener, self, m_input);
    ++self->m_sceneUpdates;
  }

  void PointerHit::remember(double lx, double ly, const SurfaceHit& surface) {
    m_last = {
        .x = lx,
        .y = ly,
        .sceneUpdates = m_sceneUpdates,
        .surface = surface,
        // A lock hides every window from the pointer without necessarily touching the scene first.
        .valid = m_update.link.next != nullptr && m_input.link.next != nullptr && !m_session.hidden(),
    };
  }

  const SurfaceHit* PointerHit::current(const Found& found, double lx, double ly) const {
    if (!found.valid || found.x != lx || found.y != ly || found.sceneUpdates != m_sceneUpdates || m_session.hidden()) {
      return nullptr;
    }
    return &found.surface;
  }

} // namespace umbriel
