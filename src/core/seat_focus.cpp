#include "core/seat_focus.h"

#include "wlr.h"

namespace umbriel {

  wlr_surface* SeatFocus::surface() const {
    return m_seat != nullptr ? m_seat->keyboard_state.focused_surface : nullptr;
  }

} // namespace umbriel
