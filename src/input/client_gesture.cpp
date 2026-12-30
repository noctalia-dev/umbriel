#include "input/client_gesture.h"

#include "core/event_time.h"
#include "pointer-gestures-unstable-v1-server-protocol.h"
#include "wlr.h"

#include <utility>

namespace umbriel {

  ClientGesture::ClientGesture(wlr_seat* seat)
      : m_seat(seat), m_manager(wlr_pointer_gestures_v1_create(seat->display)) {
    m_pointerFocusChange.notify = onPointerFocusChange;
    wl_signal_add(&seat->pointer_state.events.focus_change, &m_pointerFocusChange);
  }

  ClientGesture::~ClientGesture() { wl_list_remove(&m_pointerFocusChange.link); }

  void ClientGesture::begin(Kind kind) {
    cancel();
    const wlr_seat_client* focused = m_seat->pointer_state.focused_client;
    if (focused == nullptr) {
      return;
    }
    m_kind = kind;
    m_client = focused->client;
  }

  void ClientGesture::beginSwipe(uint32_t timeMsec, uint32_t fingers) {
    begin(Kind::Swipe);
    wlr_pointer_gestures_v1_send_swipe_begin(m_manager, m_seat, timeMsec, fingers);
  }

  void ClientGesture::updateSwipe(uint32_t timeMsec, double dx, double dy) {
    if (m_kind == Kind::Swipe) {
      wlr_pointer_gestures_v1_send_swipe_update(m_manager, m_seat, timeMsec, dx, dy);
    }
  }

  void ClientGesture::beginPinch(uint32_t timeMsec, uint32_t fingers) {
    begin(Kind::Pinch);
    wlr_pointer_gestures_v1_send_pinch_begin(m_manager, m_seat, timeMsec, fingers);
  }

  void ClientGesture::updatePinch(uint32_t timeMsec, const Pinch& pinch) {
    if (m_kind == Kind::Pinch) {
      wlr_pointer_gestures_v1_send_pinch_update(
          m_manager, m_seat, timeMsec, pinch.dx, pinch.dy, pinch.scale, pinch.rotation
      );
    }
  }

  void ClientGesture::beginHold(uint32_t timeMsec, uint32_t fingers) {
    begin(Kind::Hold);
    wlr_pointer_gestures_v1_send_hold_begin(m_manager, m_seat, timeMsec, fingers);
  }

  void ClientGesture::cancel() { end(m_kind, monotonicMsec(), true); }

  // Sent without wlroots, which addresses whoever has the pointer focus now: the focus may already have moved on.
  void ClientGesture::end(Kind kind, uint32_t timeMsec, bool cancelled) {
    if (m_kind == Kind::None || m_kind != kind) {
      return;
    }
    m_kind = Kind::None;
    wl_client* client = std::exchange(m_client, nullptr);
    wlr_seat_client* seatClient = wlr_seat_client_for_wl_client(m_seat, client);
    if (seatClient == nullptr) {
      return;
    }
    const uint32_t serial = wlr_seat_client_next_serial(seatClient);
    const auto sendEach = [client](const wl_list& gestures, auto send) {
      wl_resource* gesture = nullptr;
      wl_resource_for_each(gesture, &gestures) {
        if (wl_resource_get_client(gesture) == client) {
          send(gesture);
        }
      }
    };
    switch (kind) {
    case Kind::None:
      return;
    case Kind::Swipe:
      sendEach(m_manager->swipes, [&](wl_resource* gesture) {
        zwp_pointer_gesture_swipe_v1_send_end(gesture, serial, timeMsec, cancelled ? 1 : 0);
      });
      return;
    case Kind::Pinch:
      sendEach(m_manager->pinches, [&](wl_resource* gesture) {
        zwp_pointer_gesture_pinch_v1_send_end(gesture, serial, timeMsec, cancelled ? 1 : 0);
      });
      return;
    case Kind::Hold:
      sendEach(m_manager->holds, [&](wl_resource* gesture) {
        zwp_pointer_gesture_hold_v1_send_end(gesture, serial, timeMsec, cancelled ? 1 : 0);
      });
      return;
    }
  }

  void ClientGesture::onPointerFocusChange(wl_listener* listener, void* /*data*/) {
    ClientGesture* self;
    self = wl_container_of(listener, self, m_pointerFocusChange);
    // wlroots updates focused_client before emitting focus_change.
    const wlr_seat_client* focused = self->m_seat->pointer_state.focused_client;
    if (self->m_kind != Kind::None && (focused == nullptr || focused->client != self->m_client)) {
      self->cancel();
    }
  }

} // namespace umbriel
