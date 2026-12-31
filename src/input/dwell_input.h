#pragma once

#include "core/session_context.h"
#include "input/dwell.h"

#include <cstdint>
#include <wayland-server-protocol.h>

struct wl_event_source;
struct wlr_cursor;

namespace umbriel {

  class EffectRegistry;
  class PointerButtons;

  // Clicks for a user who only moves the pointer. Feeds pointer motion to the dwell clicker, runs its timer, and sends
  // its clicks down the path of a device button.
  class DwellInput {
  public:
    DwellInput(const wlr_cursor& pointer, SessionContext session, EffectRegistry& effects, PointerButtons& buttons);
    ~DwellInput();

    DwellInput(const DwellInput&) = delete;
    DwellInput& operator=(const DwellInput&) = delete;

    const DwellClicker& clicker() const { return m_clicker; }

    void applyConfig();
    // A device moved the pointer. Compositor warps do not count: the user aimed at nothing. `busy` while the user holds
    // a button or drags something, when a dwell must not click.
    void pointerMoved(bool busy);
    void deviceButton(uint32_t button, bool pressed);

    void toggleEnabled();
    void setMode(DwellClickMode mode);
    void toggleLock() { m_clicker.toggleLock(); }
    void cancelDrag();
    // Something else takes the pointer: drops a pending click and ends a drag.
    void cancel();

  private:
    static int onTimer(void* data);
    void perform(const DwellClickAction& action);
    void sendButton(uint32_t timeMsec, uint32_t button, wl_pointer_button_state state);
    // Ends the drag whose press this sent, when `released`.
    void releaseDrag(bool released);
    // Brings the timer and the progress ring in line with the clicker.
    void sync();

    const wlr_cursor& m_pointer;
    SessionContext m_session;
    EffectRegistry& m_effects;
    PointerButtons& m_buttons;
    DwellClicker m_clicker;
    wl_event_source* m_timer = nullptr;
    uint64_t m_scheduledSeq = 0;
    bool m_indicatorShown = false;
  };

} // namespace umbriel
