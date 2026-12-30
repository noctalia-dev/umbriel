#pragma once

#include <cstdint>
#include <functional>

struct wl_event_loop;
struct wl_event_source;

namespace umbriel {

  class DesktopOutput;
  class Overview;
  class Workspace;

  // Scrolls what lies under a drag held against an edge: a strip of columns, and the overview's workspace rows. Each
  // has its own dwell before it moves.
  class DragEdgeScroll {
  public:
    // Card drags can scroll the hovered strip and workspace rows independently.
    // File drags and tiled moves scroll only the active strip.
    struct Targets {
      Workspace* workspace = nullptr;
      double workspaceSpeed = 0; // logical pixels per second
      DesktopOutput* filmstrip = nullptr;
      double filmstripSpeed = 0;
      // Set for a card drag, whose strip the overview pans.
      Overview* overview = nullptr;
    };

    // `targets` reports what the drag is against right now.
    DragEdgeScroll(wl_event_loop* loop, std::function<Targets()> targets);
    ~DragEdgeScroll();

    DragEdgeScroll(const DragEdgeScroll&) = delete;
    DragEdgeScroll& operator=(const DragEdgeScroll&) = delete;

    void update();
    void cancel();
    // Called by a workspace being destroyed.
    void forget(const Workspace* workspace);

  private:
    struct Clock {
      uint32_t since = 0;
      bool moving = false;
      uint32_t advance(uint32_t now, uint32_t delay);
    };
    static int onTimer(void* data);
    int tick();
    void settleStrip();

    wl_event_loop* m_loop = nullptr;
    std::function<Targets()> m_targets;
    wl_event_source* m_timer = nullptr;
    bool m_armed = false;
    Targets m_active;
    Clock m_stripClock;
    Clock m_rowClock;
  };

} // namespace umbriel
