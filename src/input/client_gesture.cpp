#include "input/client_gesture.h"

#include "core/event_time.h"
#include "wlr.h"

namespace umbriel {

  ClientGesture::ClientGesture(wlr_seat* seat)
      : m_seat(seat), m_manager(wlr_pointer_gestures_v1_create(seat->display)) {}

  void ClientGesture::beginSwipe(uint32_t timeMsec, uint32_t fingers) {
    m_swiping = true;
    wlr_pointer_gestures_v1_send_swipe_begin(m_manager, m_seat, timeMsec, fingers);
  }

  void ClientGesture::updateSwipe(uint32_t timeMsec, double dx, double dy) {
    wlr_pointer_gestures_v1_send_swipe_update(m_manager, m_seat, timeMsec, dx, dy);
  }

  void ClientGesture::endSwipe(uint32_t timeMsec, bool cancelled) {
    m_swiping = false;
    wlr_pointer_gestures_v1_send_swipe_end(m_manager, m_seat, timeMsec, cancelled);
  }

  void ClientGesture::beginPinch(uint32_t timeMsec, uint32_t fingers) {
    wlr_pointer_gestures_v1_send_pinch_begin(m_manager, m_seat, timeMsec, fingers);
  }

  void ClientGesture::updatePinch(uint32_t timeMsec, const Pinch& pinch) {
    wlr_pointer_gestures_v1_send_pinch_update(
        m_manager, m_seat, timeMsec, pinch.dx, pinch.dy, pinch.scale, pinch.rotation
    );
  }

  void ClientGesture::endPinch(uint32_t timeMsec, bool cancelled) {
    wlr_pointer_gestures_v1_send_pinch_end(m_manager, m_seat, timeMsec, cancelled);
  }

  void ClientGesture::beginHold(uint32_t timeMsec, uint32_t fingers) {
    wlr_pointer_gestures_v1_send_hold_begin(m_manager, m_seat, timeMsec, fingers);
  }

  void ClientGesture::endHold(uint32_t timeMsec, bool cancelled) {
    wlr_pointer_gestures_v1_send_hold_end(m_manager, m_seat, timeMsec, cancelled);
  }

  void ClientGesture::cancel() {
    if (m_swiping) {
      endSwipe(monotonicMsec(), true);
    }
  }

} // namespace umbriel
