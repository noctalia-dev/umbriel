#include "input/input_activity.h"

#include "wlr.h"

namespace umbriel {

  void InputActivity::noteContinued() { wlr_idle_notifier_v1_notify_activity(m_notifier, m_seat.seat()); }

  void InputActivity::noteStarted() {
    m_wakeOutputs();
    noteContinued();
  }

} // namespace umbriel
