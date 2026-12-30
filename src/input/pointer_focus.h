#pragma once

#include "core/session_context.h"
#include "input/input_path.h"
#include "input/input_targets.h"

#include <cstdint>

namespace umbriel {

  class Cursor;
  struct SurfaceHit;

  // Which surface the pointer is on, as its client sees it. The only ways compositor code may change pointer focus:
  // while a client holds an implicit grab (any button down, no client drag) focus stays on the surface that received
  // the press, because wlroots drops its pressed-button bookkeeping on every focus change, which would leave the client
  // with a button held forever. An already focused surface receives a motion instead, so a press never uses a position
  // from before the surface moved under the cursor.
  class PointerFocus {
  public:
    PointerFocus(Cursor& cursor, SessionContext session, InputTargets targets, InputPath path)
        : m_cursor(cursor), m_session(session), m_targets(targets), m_path(path) {}

    PointerFocus(const PointerFocus&) = delete;
    PointerFocus& operator=(const PointerFocus&) = delete;

    void set(const SurfaceHit& hit, uint32_t timeMsec);
    void clear();
    // Clear pointer focus even while a client holds a button: a session lock
    // takes the seat away entirely, and a tablet handing a stroke back to
    // tablet-v2 must not leave the surface receiving doubled input.
    void clearOverridingGrab();
    // Re-resolve pointer focus against the surface under the cursor.
    void refresh();
    // True while a client owns an implicit pointer grab, which pins focus.
    bool pinned() const;
    // The pointer would land on a different surface or position than the focused client last saw.
    bool stale(const SurfaceHit& hit) const;

  private:
    Cursor& m_cursor;
    SessionContext m_session;
    InputTargets m_targets;
    InputPath m_path;
  };

} // namespace umbriel
