#pragma once

#include "core/session_context.h"
#include "input/input_targets.h"

#include <cstdint>

struct wl_event_source;
struct wlr_cursor;

namespace umbriel {

  class CardDrag;
  class DesktopOutput;
  class PointerGrab;
  class Workspace;

  // Scrolls what lies under a drag held against an edge: a strip of columns, and the overview's workspace rows. Each
  // has its own dwell before it moves.
  class DragEdgeScroll {
  public:
    DragEdgeScroll(const wlr_cursor& pointer, SessionContext session, InputTargets targets, const PointerGrab& grab);
    ~DragEdgeScroll();

    DragEdgeScroll(const DragEdgeScroll&) = delete;
    DragEdgeScroll& operator=(const DragEdgeScroll&) = delete;

    // The pointer moved, or what lies under it did.
    void update();
    void cancel();
    // Called by a workspace being destroyed.
    void forget(const Workspace* workspace);

  private:
    // Card drags can scroll the hovered strip and workspace rows independently.
    // File drags and tiled moves scroll only the active strip.
    struct Targets {
      Workspace* workspace = nullptr;
      double workspaceSpeed = 0; // logical pixels per second
      DesktopOutput* filmstrip = nullptr;
      double filmstripSpeed = 0;
      // Set for a card drag, whose strip the overview pans.
      CardDrag* card = nullptr;
    };

    struct Clock {
      uint32_t since = 0;
      bool moving = false;
      uint32_t advance(uint32_t now, uint32_t delay);
    };
    // What the drag is against right now.
    Targets findTargets() const;
    static int onTimer(void* data);
    int tick();
    void settleStrip();

    const wlr_cursor& m_pointer;
    SessionContext m_session;
    InputTargets m_targets;
    const PointerGrab& m_grab;
    wl_event_source* m_timer = nullptr;
    bool m_armed = false;
    Targets m_active;
    Clock m_stripClock;
    Clock m_rowClock;
  };

} // namespace umbriel
