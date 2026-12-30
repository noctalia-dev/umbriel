#include "scene/effect_cadence.h"

#include "config/config.h"
#include "wlr.h"

#include <utility>

namespace umbriel {

  EffectCadence::~EffectCadence() {
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
    }
  }

  void EffectCadence::request() {
    m_requested = true;
    wlr_output_schedule_frame(m_output);
  }

  bool EffectCadence::takeRequest() { return std::exchange(m_requested, false); }

  bool EffectCadence::intervalElapsed(uint64_t nowMsec) const {
    // A delay of 1 ms is the helper's "due now".
    return effectFrameDelayMs(config().effects.maxFps, nowMsec, m_lastFrameMsec) <= 1;
  }

  void EffectCadence::frameBegan(uint64_t nowMsec) {
    m_lastFrameMsec = nowMsec;
    disarm();
  }

  void EffectCadence::arm(uint64_t nowMsec) {
    const uint64_t delay = effectFrameDelayMs(config().effects.maxFps, nowMsec, m_lastFrameMsec);
    if (delay == 0) {
      disarm();
      request();
      return;
    }
    if (m_armed) {
      return;
    }
    if (m_timer == nullptr) {
      m_timer = wl_event_loop_add_timer(m_output->event_loop, onTimer, this);
    }
    wl_event_source_timer_update(m_timer, static_cast<int>(delay));
    m_armed = true;
  }

  void EffectCadence::disarm() {
    if (m_armed) {
      wl_event_source_timer_update(m_timer, 0);
      m_armed = false;
    }
  }

  int EffectCadence::onTimer(void* data) {
    auto* self = static_cast<EffectCadence*>(data);
    self->m_armed = false;
    self->request();
    return 0;
  }

} // namespace umbriel
