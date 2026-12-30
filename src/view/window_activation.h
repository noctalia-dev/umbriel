#pragma once

#include <functional>

namespace umbriel {

  class FocusManager;
  class Overview;
  class SeatFocus;
  class StateEvents;
  class View;

  // What focus gives a window, and how it asks for it while it has none.
  class WindowActivation {
  public:
    WindowActivation(
        View& view, SeatFocus& seat, StateEvents& events, FocusManager& focus, const Overview& overview,
        const std::function<void(View&)>& warpPointer
    );

    WindowActivation(const WindowActivation&) = delete;
    WindowActivation& operator=(const WindowActivation&) = delete;

    // Mechanism only: applies seat keyboard, activation chrome, and raise. Policy lives in FocusManager::focusView; do
    // not call from input/event code. `withKeyboard` is false while overview owns the seat: chrome and activation still
    // update, the keyboard enter is deferred to the close.
    // `raise` lifts the view to the top of its stack; a hover that only focuses passes false so the visual order
    // keeps the window the pointer swept across underneath.
    void focus(bool withKeyboard = true, bool raise = true);
    // Another client activated the window through its foreign-toplevel handle.
    void activateForeign();
    // Seat-global activation, tracked independently of the per-workspace focus
    // state the IPC `focused` field reports.
    bool activated() const { return m_activated; }
    void set(bool activated);
    bool urgent() const { return m_urgent; }
    void setUrgent(bool urgent);
    // The window has focus: end its urgency and withdraw the X11 state that asked for it.
    void acknowledgeAttention();

  private:
    View& m_view;
    SeatFocus& m_seat;
    StateEvents& m_events;
    FocusManager& m_focus;
    const Overview& m_overview;
    const std::function<void(View&)>& m_warpPointer;

    bool m_activated = false;
    bool m_urgent = false;
  };

} // namespace umbriel
