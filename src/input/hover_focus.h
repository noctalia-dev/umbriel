#pragma once

#include "core/session_context.h"
#include "input/input_targets.h"
#include "input/pointer_hit.h"

struct wl_event_source;
struct wlr_output;

namespace umbriel {

  class AnimationClock;
  class Cursor;
  class Gestures;
  class View;
  struct SceneHit;

  // Keyboard focus that follows the pointer: onto the window it enters, onto the output it crosses to, and with
  // follows_mouse = "always" onto the window a scene change puts under it.
  class HoverFocus {
  public:
    HoverFocus(
        Cursor& cursor, SessionContext session, InputTargets targets, const AnimationClock& clock,
        const Gestures& gestures
    );
    ~HoverFocus();

    HoverFocus(const HoverFocus&) = delete;
    HoverFocus& operator=(const HoverFocus&) = delete;

    // A motion to where the pointer is now, and what the pointer was over before it when that is known: it spares the
    // walk at the old position while it is still current.
    struct Motion {
      double oldX = 0;
      double oldY = 0;
      const PointerHit::Found* origin = nullptr;
    };
    // Focuses the window in `pointed` when the motion entered it. Returns what is under the pointer afterwards, and
    // refreshes `hit`, when given, if focusing changed the scene there.
    SurfaceHit follow(const SurfaceHit& pointed, const Motion& motion, SceneHit* hit = nullptr);
    // Notices which output the pointer is on. Crossing heads updates seat focus like a workspace switch.
    void crossOutput(bool allowFocusChange = true);

    // A logical focus change can leave the pointer over a different window without crossing a scene boundary. Let the
    // next eligible pointer or tablet hover re-evaluate focus once.
    void invalidate() { m_invalidated = true; }
    // The cursor was carried to `view` rather than moved onto it, so it counts as already seen.
    void noteCarriedTo(View* view) { m_view = view; }
    // The keyboard escaped `view`: hovering on inside it must not focus it again.
    void keepFocusAway() { m_invalidated = false; }
    void forgetView(const View* view);

    // With follows_mouse = "always", focus the window under a stationary pointer once the scene settles after a change
    // nobody aimed at a window: a workspace switch, a close, a layout command. Any later focus choice cancels it.
    void refocusAfterSceneChange();
    void cancelSceneRefocus() { m_scenePending = false; }
    // Content came to rest: a pending scene refocus can check again.
    void sceneSettled();

  private:
    // Whether focus stays put while the pointer rests over `view`: a confinement the keyboard escaped, or a parent of
    // the focused transient (except after an explicit strip scroll revealed the parent).
    bool keepsFocus(View& view, bool afterStripScroll) const;
    static void onSceneIdle(void* data);
    void applySceneRefocus();

    Cursor& m_cursor;
    SessionContext m_session;
    InputTargets m_targets;
    const AnimationClock& m_clock;
    const Gestures& m_gestures;
    bool m_invalidated = false;
    // The window the pointer was over at the last hover decision. Sloppy hover refreshes only when another window is
    // under the pointer now.
    View* m_view = nullptr;
    wlr_output* m_output = nullptr;
    bool m_scenePending = false;
    wl_event_source* m_sceneIdle = nullptr;
  };

} // namespace umbriel
