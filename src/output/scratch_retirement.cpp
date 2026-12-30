#include "output/scratch_retirement.h"

#include "scene/close_snapshots.h"
#include "scene/desktop_output.h"
#include "wlr.h"

namespace umbriel {

  ScratchRetirement::~ScratchRetirement() {
    if (m_idle != nullptr) {
      wl_event_source_remove(m_idle);
    }
  }

  bool ScratchRetirement::deferred() const {
    return m_pending || m_idle != nullptr || m_snapshots.windowClosingOn(&m_output);
  }

  void ScratchRetirement::request(bool drawing) {
    // Any output can finish the animation. Defer eviction until this output draws without the snapshot.
    m_pending = true;
    if (!m_output.wlr()->enabled) {
      retireWhenIdle();
    } else if (!drawing) {
      wlr_output_schedule_frame(m_output.wlr());
    }
  }

  void ScratchRetirement::frameDrawn() {
    if (m_pending) {
      retireWhenIdle();
    }
  }

  void ScratchRetirement::outputDisabled() {
    if (deferred()) {
      retireWhenIdle();
    }
  }

  void ScratchRetirement::retireWhenIdle() {
    m_pending = false;
    if (m_idle != nullptr) {
      return;
    }
    // If the output is enabled again by then, let any newer close finish first.
    m_idle = wl_event_loop_add_idle(
        m_output.wlr()->event_loop,
        [](void* data) {
          auto* self = static_cast<ScratchRetirement*>(data);
          self->m_idle = nullptr;
          if (!self->m_output.wlr()->enabled || !self->deferred()) {
            fx_renderer_retire_output_scratch(self->m_output.wlr());
          }
        },
        this
    );
  }

} // namespace umbriel
