#pragma once

namespace umbriel {

  class SeatFocus;
  class SessionState;
  class StateEvents;

  // The session as a part of the compositor sees it: whether it is hidden or ending, who holds the keyboard, and where
  // to report inspectable changes.
  struct SessionContext {
    const SessionState& state;
    SeatFocus& seat;
    StateEvents& events;
  };

} // namespace umbriel
