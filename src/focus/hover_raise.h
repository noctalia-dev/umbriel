#pragma once

#include <functional>

struct wl_event_loop;
struct wl_event_source;

namespace umbriel {

  class View;

  // Raises a window hover has focused once the pointer has dwelt on it. Leaving the window stops the dwell, and
  // re-entering starts it again.
  class HoverRaise {
  public:
    HoverRaise(wl_event_loop* loop, std::function<void()> dwelt) : m_loop(loop), m_dwelt(std::move(dwelt)) {}
    ~HoverRaise() { cancel(); }

    HoverRaise(const HoverRaise&) = delete;
    HoverRaise& operator=(const HoverRaise&) = delete;

    void start(View* view);
    void cancel();
    // A hit test reports continuous hover; a real re-entry can restart a cancelled dwell.
    void noteHover(View* view, bool entered);
    // The window waiting to be raised, or null.
    View* view() const { return m_view; }

  private:
    static int onTimer(void* data);
    void arm();
    void disarm();

    wl_event_loop* m_loop;
    std::function<void()> m_dwelt;
    View* m_view = nullptr;
    wl_event_source* m_timer = nullptr;
  };

} // namespace umbriel
