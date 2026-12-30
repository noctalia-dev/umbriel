#pragma once

#include <cstdint>
#include <wayland-server-core.h>

struct wlr_pointer_gestures_v1;
struct wlr_seat;

namespace umbriel {

  // A touchpad gesture that belongs to the client under the pointer. The client that heard it begin also hears it end,
  // once: when the fingers lift, when the compositor takes input away, or when the pointer focus leaves the client. No
  // other client hears the rest of it.
  class ClientGesture {
  public:
    // Announces pointer-gestures.
    explicit ClientGesture(wlr_seat* seat);
    ~ClientGesture();

    ClientGesture(const ClientGesture&) = delete;
    ClientGesture& operator=(const ClientGesture&) = delete;

    void beginSwipe(uint32_t timeMsec, uint32_t fingers);
    void updateSwipe(uint32_t timeMsec, double dx, double dy);
    void endSwipe(uint32_t timeMsec, bool cancelled) { end(Kind::Swipe, timeMsec, cancelled); }

    void beginPinch(uint32_t timeMsec, uint32_t fingers);
    struct Pinch {
      double dx = 0;
      double dy = 0;
      double scale = 1;
      double rotation = 0;
    };
    void updatePinch(uint32_t timeMsec, const Pinch& pinch);
    void endPinch(uint32_t timeMsec, bool cancelled) { end(Kind::Pinch, timeMsec, cancelled); }

    void beginHold(uint32_t timeMsec, uint32_t fingers);
    void endHold(uint32_t timeMsec, bool cancelled) { end(Kind::Hold, timeMsec, cancelled); }

    // The compositor takes the gesture away from the client.
    void cancel();

  private:
    enum class Kind : uint8_t { None, Swipe, Pinch, Hold };

    void begin(Kind kind);
    void end(Kind kind, uint32_t timeMsec, bool cancelled);
    static void onPointerFocusChange(wl_listener* listener, void* data);

    wlr_seat* m_seat;
    wlr_pointer_gestures_v1* m_manager;
    Kind m_kind = Kind::None;
    // The client that heard the gesture begin. Its pointer focus outlives neither the client nor this.
    wl_client* m_client = nullptr;
    wl_listener m_pointerFocusChange{};
  };

} // namespace umbriel
