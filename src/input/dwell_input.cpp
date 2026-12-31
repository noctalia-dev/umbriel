#include "input/dwell_input.h"

#include "config/config.h"
#include "core/event_time.h"
#include "core/seat_focus.h"
#include "input/pointer_buttons.h"
#include "scene/effect_registry.h"
#include "wlr.h"

#include <linux/input-event-codes.h>

namespace umbriel {

  DwellInput::DwellInput(
      const wlr_cursor& pointer, SessionContext session, EffectRegistry& effects, PointerButtons& buttons
  )
      : m_pointer(pointer), m_session(session), m_effects(effects), m_buttons(buttons),
        m_clicker(config().input.dwellClick) {}

  DwellInput::~DwellInput() {
    if (m_timer != nullptr) {
      wl_event_source_remove(m_timer);
    }
  }

  void DwellInput::applyConfig() {
    releaseDrag(m_clicker.updateConfig(config().input.dwellClick));
    sync();
  }

  void DwellInput::pointerMoved(bool busy) {
    if (!m_clicker.isEnabled() || (busy && !m_clicker.isDragging())) {
      return;
    }
    m_clicker.onMotion({m_pointer.x, m_pointer.y}, DwellClicker::Clock::now());
    sync();
  }

  void DwellInput::deviceButton(uint32_t button, bool pressed) {
    releaseDrag(m_clicker.onPhysicalButton(button, pressed));
    sync();
  }

  void DwellInput::toggleEnabled() {
    releaseDrag(m_clicker.toggleEnabled());
    sync();
  }

  void DwellInput::setMode(DwellClickMode mode) {
    releaseDrag(m_clicker.setMode(mode));
    sync();
  }

  void DwellInput::cancelDrag() {
    releaseDrag(m_clicker.cancelDrag());
    sync();
  }

  void DwellInput::cancel() {
    releaseDrag(m_clicker.resetAll());
    sync();
  }

  int DwellInput::onTimer(void* data) {
    auto* self = static_cast<DwellInput*>(data);
    if (const std::optional<DwellClickAction> action = self->m_clicker.onTimer(DwellClicker::Clock::now())) {
      self->perform(*action);
    }
    self->sync();
    return 0;
  }

  void DwellInput::perform(const DwellClickAction& action) {
    const uint32_t now = monotonicMsec();
    const auto click = [this](uint32_t timeMsec, uint32_t button) {
      sendButton(timeMsec, button, WL_POINTER_BUTTON_STATE_PRESSED);
      sendButton(timeMsec, button, WL_POINTER_BUTTON_STATE_RELEASED);
    };
    if (const auto* single = std::get_if<DwellSingleClick>(&action)) {
      click(now, single->button);
    } else if (std::holds_alternative<DwellDoubleClick>(action)) {
      click(now, BTN_LEFT);
      click(now + 1, BTN_LEFT);
    } else if (const auto* drag = std::get_if<DwellDragClick>(&action)) {
      sendButton(now, BTN_LEFT, drag->pressed ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
    }
  }

  void DwellInput::sendButton(uint32_t timeMsec, uint32_t button, wl_pointer_button_state state) {
    m_buttons.handle(this, timeMsec, button, state);
    wlr_seat_pointer_notify_frame(m_session.seat.seat());
  }

  void DwellInput::releaseDrag(bool released) {
    if (released) {
      sendButton(monotonicMsec(), BTN_LEFT, WL_POINTER_BUTTON_STATE_RELEASED);
    }
  }

  void DwellInput::sync() {
    if (const bool shown = m_clicker.areAnimationsOngoing(); shown != m_indicatorShown) {
      m_indicatorShown = shown;
      m_effects.forgetPointerOutput();
      m_effects.applyOutputEffects();
    }
    const std::optional<int> durationMs = m_clicker.timerDurationMs();
    if (!durationMs) {
      if (m_timer != nullptr) {
        wl_event_source_timer_update(m_timer, 0);
      }
      m_scheduledSeq = m_clicker.timerSeq();
      return;
    }
    if (m_timer != nullptr && m_scheduledSeq == m_clicker.timerSeq()) {
      return;
    }
    if (m_timer == nullptr) {
      m_timer = wl_event_loop_add_timer(wl_display_get_event_loop(m_session.seat.seat()->display), onTimer, this);
    }
    m_scheduledSeq = m_clicker.timerSeq();
    wl_event_source_timer_update(m_timer, *durationMs);
  }

} // namespace umbriel
