#pragma once

#include <cstdint>

struct wlr_pointer_gestures_v1;
struct wlr_seat;

namespace umbriel {

  // Forwards touchpad gestures to the client under the pointer.
  class ClientGesture {
  public:
    // Announces pointer-gestures.
    explicit ClientGesture(wlr_seat* seat);

    ClientGesture(const ClientGesture&) = delete;
    ClientGesture& operator=(const ClientGesture&) = delete;

    void beginSwipe(uint32_t timeMsec, uint32_t fingers);
    void updateSwipe(uint32_t timeMsec, double dx, double dy);
    void endSwipe(uint32_t timeMsec, bool cancelled);

    void beginPinch(uint32_t timeMsec, uint32_t fingers);
    struct Pinch {
      double dx = 0;
      double dy = 0;
      double scale = 1;
      double rotation = 0;
    };
    void updatePinch(uint32_t timeMsec, const Pinch& pinch);
    void endPinch(uint32_t timeMsec, bool cancelled);

    void beginHold(uint32_t timeMsec, uint32_t fingers);
    void endHold(uint32_t timeMsec, bool cancelled);

    // The compositor takes a swipe away from the client.
    void cancel();

  private:
    wlr_seat* m_seat;
    wlr_pointer_gestures_v1* m_manager;
    bool m_swiping = false;
  };

} // namespace umbriel
