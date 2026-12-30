#pragma once

#include "scene/scene_context.h"

#include <functional>
#include <string>

namespace umbriel {
  class FocusManager;
  class Overlays;
  class Overview;
  class SessionState;

  // Takes the desktop off the screen and away from the input, and gives it back. A lock hides it before confirming
  // itself; handing the display over at exit hides it without any lock. The only writer of SessionState::hidden().
  class SessionIsolation {
  public:
    struct Hooks {
      std::function<void()> cancelGestures;
      // Ends the interactive grab and the pointer constraint.
      std::function<void()> releasePointer;
      // Which surfaces the user can see changed.
      std::function<void()> visibilityChanged;
    };

    SessionIsolation(
        SessionState& state, SceneContext scene, FocusManager& focus, Overview& overview, Overlays& overlays,
        Hooks hooks
    );

    SessionIsolation(const SessionIsolation&) = delete;
    SessionIsolation& operator=(const SessionIsolation&) = delete;

    void hideForLock();
    // The compositor is ending and nothing comes back.
    void hideForExit();
    void reveal();
    // Gives the keyboard back to the output that held it when the session was hidden. Nothing may cover the desktop
    // any more.
    void returnFocus();

  private:
    SessionState& m_state;
    SceneContext m_scene;
    FocusManager& m_focus;
    Overview& m_overview;
    Overlays& m_overlays;
    Hooks m_hooks;
    // Name of the output that held keyboard focus when the session locked, so
    // unlocking restores focus there instead of wherever the cursor rests.
    // Empty when no window was focused or that output is gone.
    std::string m_focusOutput;
  };

} // namespace umbriel
