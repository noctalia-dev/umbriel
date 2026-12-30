#pragma once

#include "core/session_context.h"
#include "input/hot_edge.h"
#include "input/input_targets.h"

#include <cstddef>

struct wl_event_source;
struct wlr_cursor;

namespace umbriel {

  class Bindings;
  class DesktopOutput;
  class HoverFocus;
  struct Keybind;

  // The corners and edges of the desktop that run an action when the pointer is pushed into them.
  class HotZones {
  public:
    HotZones(
        const wlr_cursor& pointer, SessionContext session, InputTargets targets, HoverFocus& hover, Bindings& bindings
    );
    ~HotZones();

    HotZones(const HotZones&) = delete;
    HotZones& operator=(const HotZones&) = delete;

    void applyConfig();
    // The pointer moved: runs a corner's action at once, or arms its delay.
    void updateCorner();
    // The pointer moved without the user aiming at anything. Staying in the same corner keeps its state, so an action
    // that already ran does not run again.
    void leaveCorner();
    void cancelCorner();
    // A free relative motion from the old position. `dx` and `dy` are what the device asked for.
    void pushEdge(double dx, double dy, double oldX, double oldY);
    // The pointer moved in a way that does not push against edges.
    void resetEdges() { m_edges.reset(); }

  private:
    bool blocked() const;
    bool overviewOpen() const;
    bool fullscreenBlocks(const DesktopOutput* output) const;
    const Keybind* cornerAction(size_t* index) const;
    static int onCornerTimer(void* data);

    const wlr_cursor& m_pointer;
    SessionContext m_session;
    InputTargets m_targets;
    HoverFocus& m_hover;
    Bindings& m_bindings;
    wl_event_source* m_cornerTimer = nullptr;
    bool m_cornerPending = false;
    bool m_cornerTriggered = false;
    size_t m_corner = 4;
    HotEdgeAccumulator m_edges;
  };

} // namespace umbriel
