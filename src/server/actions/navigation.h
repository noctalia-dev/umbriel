#pragma once

#include "focus/desktop.h"

#include <cstdint>
#include <utility>

extern "C" {
#include <wlr/util/box.h>
}

namespace umbriel {

  class Cursor;
  class DesktopOutput;
  class DesktopOutputs;
  class FocusManager;
  class View;
  class Workspace;

  // Takes the user to what an action chose: moves keyboard focus there, and the pointer where
  // input.cursor.follows_focus or another output calls for it. Also keeps hover focus honest after an action changed
  // what lies under the pointer.
  class Navigation {
  public:
    Navigation(Desktop desktop, FocusManager& focus, Cursor& cursor, const DesktopOutputs& outputs)
        : m_desktop(desktop), m_focus(focus), m_cursor(cursor), m_outputs(outputs) {}

    Navigation(const Navigation&) = delete;
    Navigation& operator=(const Navigation&) = delete;

    // Focuses a window a focus step reached, bringing it out from under a fullscreen tile.
    void focusWindow(View& view);
    enum class Pointer : uint8_t { Follows, Warps };
    // Focuses a window picked by name or history, showing the workspace it is on. One in a hidden scratchpad is out of
    // reach until revealWindow(). `Warps` takes the pointer there whatever the configuration says.
    void activateWindow(View& view, Pointer pointer = Pointer::Follows);
    // Shows the scratchpad holding `view`, if it is hidden, without choosing focus.
    void revealWindow(View& view);
    void focusOutput(DesktopOutput& output);
    // Switches to a workspace. Selecting the active one switches back to the previous, as workspace-switch does.
    void selectWorkspace(Workspace& workspace);
    // Shows exactly this workspace.
    void showWorkspace(Workspace& workspace);
    // The active workspace's windows went to `workspace`: shows it and focuses the window it remembers, wherever the
    // strip rests.
    void followWindowsTo(Workspace& workspace);
    // A workspace was brought to the pointer's output, `output`.
    void workspaceArrived(DesktopOutput& output);

    // The pointer goes to `view`, if it is configured to follow focus. False when it stayed.
    bool pointerToWindow(View* view);
    // The same for the box a window is still heading for.
    void pointerToBox(const wlr_box& box);
    // Actions resolve against the output under the pointer, so focus never leaves it behind on another one.
    void pointerToOutput(DesktopOutput& output);
    // `view` was moved to another workspace and focus went along.
    void followWindow(View& view);

    // Runs `move`, a command that may move the focused window, and lets the pointer follow it. Returns its result.
    template <typename Move> bool carryPointer(Move&& move) {
      const FocusedWindow before = focusedWindow();
      const bool moved = std::forward<Move>(move)();
      follow(before);
      return moved;
    }
    // Something other than the pointer changed the windows under it. Passes `changed` through.
    bool sceneChanged(bool changed);
    // The strip scrolled on purpose, so hover waits for it to settle and the pointer to move.
    void stripScrolled(Workspace& workspace);

  private:
    // The focused window with where it rests, to tell whether a command moved it. Null when nothing would follow it.
    struct FocusedWindow {
      View* view = nullptr;
      wlr_box target{};
    };
    FocusedWindow focusedWindow();
    void follow(const FocusedWindow& before);
    bool followsFocus() const;

    Desktop m_desktop;
    FocusManager& m_focus;
    Cursor& m_cursor;
    const DesktopOutputs& m_outputs;
  };

} // namespace umbriel
