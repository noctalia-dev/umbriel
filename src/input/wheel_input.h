#pragma once

#include "core/session_context.h"
#include "input/input_path.h"
#include "input/input_targets.h"

#include <cstdint>

struct wlr_pointer_axis_event;

namespace umbriel {

  class Cursor;
  class View;
  enum class WheelDirection;

  // Wheel and touchpad scrolling: whether it goes to the overview, a title bar, a tab bar, a bind or the client under
  // the pointer. Counts the notches of everything but clients itself.
  class WheelInput {
  public:
    WheelInput(Cursor& cursor, SessionContext session, InputTargets targets, InputPath path)
        : m_cursor(cursor), m_session(session), m_targets(targets), m_path(path) {}

    WheelInput(const WheelInput&) = delete;
    WheelInput& operator=(const WheelInput&) = delete;

    void handle(const wlr_pointer_axis_event& event);
    // Discard partial notches when compositor-owned wheel input changes context.
    void reset();
    void forgetView(const View* view);

  private:
    struct Step {
      const wlr_pointer_axis_event& event;
      bool vertical = false;
      WheelDirection direction{};
      // Travel in wheel notches, a fraction for smooth scrolling.
      double notches = 0;
      uint32_t modifiers = 0;
      double& accumulated(double (&travel)[2]) const { return travel[vertical ? 0 : 1]; }
    };

    // Each returns true when it took the step.
    bool scrollOverview(const Step& step);
    // Step through the tabs of the bar under the pointer.
    bool scrollTabBar(const Step& step);
    // Run the title bar action for the notches.
    bool scrollTitleBar(const Step& step);
    // The window whose empty title bar space takes the wheel at the pointer, or null.
    View* titleBarTarget() const;
    void deliver(const Step& step);
    void runBinds(const Step& step);

    Cursor& m_cursor;
    SessionContext m_session;
    InputTargets m_targets;
    InputPath m_path;
    // Partial notches, vertical and horizontal.
    double m_travel[2]{};
    // The partial notch over m_titleBarView's title bar; it counts only while that view is set.
    double m_titleBarTravel = 0.0;
    View* m_titleBarView = nullptr;
  };

} // namespace umbriel
