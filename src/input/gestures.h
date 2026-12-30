#pragma once

#include "core/gesture_physics.h"
#include "core/session_context.h"
#include "core/swipe_tracker.h"
#include "input/client_gesture.h"
#include "input/input_path.h"
#include "input/input_targets.h"
#include "input/swipe_binding.h"
#include "overview/hooks.h"

#include <cstdint>
#include <wayland-server-core.h>

namespace umbriel {

  class DesktopOutput;
  class Cursor;
  class Workspace;
  class WorkspaceGroup;
  enum class WorkspaceAxis;

  // Recognizes touchpad gestures and runs the ones that belong to the compositor: strip scrolls, workspace switches and
  // the overview. The rest go to the client under the pointer.
  class Gestures {
  public:
    Gestures(Cursor& cursor, SessionContext session, InputTargets targets, InputPath path);
    ~Gestures();

    Gestures(const Gestures&) = delete;
    Gestures& operator=(const Gestures&) = delete;

    // Settles whatever runs as a cancelled gesture would, a client's included.
    void cancelActive();
    void cancelForOutput(DesktopOutput* output);
    // Settle every compositor-owned gesture before a layout change replaces the
    // objects and axes it captured. Client-forwarded gestures are left alone.
    void cancelForLayoutChange();
    // Ends an in-flight workspace swipe without settling its slide, for the overview to finish on the filmstrip.
    SwipePick pickSwitchForOverview();
    // Mouse-button bindings use the same overscroll, velocity projection, and
    // column settling as the three-finger strip gesture, but pointer travel is
    // mapped one-to-one to content travel. The point picks the strip: the active
    // workspace, or the overview row under it while the overview is up.
    [[nodiscard]] bool beginPointerScroll(double lx, double ly);
    // Pans the strip of a workspace on screen, for a drag that grabbed one of its tiles: the pointer may have crossed
    // onto another output by the time the drag commits.
    [[nodiscard]] bool beginPointerScroll(Workspace* workspace);
    void updatePointerScroll(double dx, double dy, uint32_t timeMsec);
    void endPointerScroll(bool cancelled, uint32_t timeMsec);
    // A gesture or pointer scroll is moving compositor content.
    bool movingContent() const {
      return m_state != State::Idle && m_state != State::Forward && m_state != State::Pending;
    }

  private:
    enum class State { Idle, Forward, Pending, Scroll, Switch, Overview, OverviewSelect };
    enum class ScrollSource { None, Swipe, Pointer, OverviewPointer };

    static void onSwipeBegin(wl_listener* listener, void* data);
    static void onSwipeUpdate(wl_listener* listener, void* data);
    static void onSwipeEnd(wl_listener* listener, void* data);
    static void onPinchBegin(wl_listener* listener, void* data);
    static void onPinchUpdate(wl_listener* listener, void* data);
    static void onPinchEnd(wl_listener* listener, void* data);
    static void onHoldBegin(wl_listener* listener, void* data);
    static void onHoldEnd(wl_listener* listener, void* data);

    void handleSwipeBegin(void* data);
    void handleSwipeUpdate(void* data);
    void handleSwipeEnd(void* data);
    void handlePinchBegin(void* data);
    void handlePinchUpdate(void* data);
    void handlePinchEnd(void* data);
    void handleHoldBegin(void* data);
    void handleHoldEnd(void* data);

    void finishScroll(bool cancelled, uint32_t timeMsec);
    void finishSwitch(bool cancelled, uint32_t timeMsec);
    void finishOverview(bool cancelled, uint32_t timeMsec);
    // Starts the overview swipe: travel along `direction` raises progress. `spread` picks the mode a closed overview
    // presents.
    void beginOverviewGesture(SwipeDirection direction, bool spread, uint32_t timeMsec);
    void updateOverview(double travel, uint32_t timeMsec);
    [[nodiscard]] bool beginScroll(Workspace* workspace, double scale, ScrollSource source);
    void updateScroll(double delta, uint32_t timeMsec);
    // Travel along the workspace axis, in the pixels libinput reports for it.
    void updateSwitch(double travel, uint32_t timeMsec);
    // Where a released workspace switch lands, and what the slide keeps of its speed. The release uses it, and so does
    // the overview when it takes a swipe that is still in flight.
    GesturePhysics::StepRelease switchSettle(uint32_t timeMsec);
    // A held mouse button owns the scroll state until it is released, whether it pans the active workspace or an
    // overview row. Touchpad gestures step aside for it.
    bool pointerScrollActive() const {
      return m_state == State::Scroll
          && (m_scrollSource == ScrollSource::Pointer || m_scrollSource == ScrollSource::OverviewPointer);
    }

    Cursor& m_cursor;
    SessionContext m_session;
    InputTargets m_targets;
    InputPath m_path;
    ClientGesture m_client;
    State m_state = State::Idle;
    double m_accumX = 0;
    double m_accumY = 0;
    DesktopOutput* m_output = nullptr;
    // Workspace axis of the preferred output, captured when the three-finger
    // gesture locks. An in-flight gesture keeps it even over another output.
    WorkspaceAxis m_workspaceAxis{};
    int m_naturalScrollDirection = 1;

    // Scroll state (horizontal 3-finger).
    Workspace* m_scrollWorkspace = nullptr;
    double m_scrollStart = 0;
    bool m_scrollStartCentered = false;
    // Resting range of the strip at the gesture start, so travel past either end is damped instead of hitting a wall.
    double m_scrollLow = 0;
    double m_scrollHigh = 0;
    int m_viewportPrimary = 0;
    double m_scrollScale = 1.0;
    bool m_scrollVertical = false;
    ScrollSource m_scrollSource = ScrollSource::None;
    SwipeTracker m_scrollTracker;

    // Switch state (vertical 3-finger).
    WorkspaceGroup* m_switchGroup = nullptr;
    SwipeTracker m_switchTracker;
    // Where the slide was, in steps from its base, when the gesture took it over: nonzero only when the gesture started
    // while a settle was still running.
    double m_switchStart = 0;
    bool m_hasPrev = false;
    bool m_hasNext = false;

    // Finger count of a swipe waiting for its direction.
    uint32_t m_fingers = 0;

    // Overview state: travel along m_overviewDirection opens, travel against it closes.
    bool m_overviewWasOpen = false;
    bool m_overviewSpread = false;
    SwipeDirection m_overviewDirection{};
    SwipeTracker m_overviewTracker;

    // Pinch state: the compositor consumes the gesture once begun, even after it is cancelled or its output goes.
    PinchAction m_pinchAction = PinchAction::None;
    DesktopOutput* m_pinchOutput = nullptr;
    double m_pinchBase = 1.0;
    double m_pinchZoomExponent = 1.0;
    // Absolute overview travel converted from the pinch's scale, so updates feed updateOverview() the change.
    double m_pinchOverviewTravel = 0.0;

    wl_listener m_swipeBegin{};
    wl_listener m_swipeUpdate{};
    wl_listener m_swipeEnd{};
    wl_listener m_pinchBegin{};
    wl_listener m_pinchUpdate{};
    wl_listener m_pinchEnd{};
    wl_listener m_holdBegin{};
    wl_listener m_holdEnd{};
  };

} // namespace umbriel
