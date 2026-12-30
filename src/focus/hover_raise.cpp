#include "focus/hover_raise.h"

#include "config/store.h"
#include "view/view.h"

#include <wayland-server-core.h>

namespace umbriel {

  void HoverRaise::start(View* view) {
    m_view = view;
    arm();
  }

  void HoverRaise::cancel() {
    disarm();
    m_view = nullptr;
  }

  void HoverRaise::noteHover(View* view, bool entered) {
    if (m_view == nullptr) {
      return;
    }
    if (view == nullptr || view->attachment().root() != m_view) {
      disarm();
    } else if (entered) {
      arm();
    }
  }

  void HoverRaise::arm() {
    if (m_timer != nullptr) {
      return;
    }
    m_timer = wl_event_loop_add_timer(m_loop, onTimer, this);
    if (m_timer != nullptr && wl_event_source_timer_update(m_timer, config().input.focus.hoverRaiseDelayMs) < 0) {
      disarm();
    }
  }

  void HoverRaise::disarm() {
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
      m_timer = nullptr;
    }
  }

  int HoverRaise::onTimer(void* data) {
    auto* self = static_cast<HoverRaise*>(data);
    self->disarm();
    self->m_dwelt();
    return 0;
  }

} // namespace umbriel
