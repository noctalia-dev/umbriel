#pragma once

#include "core/session_context.h"
#include "input/drop_zone_preview.h"
#include "input/input_targets.h"
#include "view/floating.h"
#include "view/pointer_hold.h"
#include "workspace/drop_target.h"

#include <cstdint>
#include <optional>

namespace umbriel {

  class Cursor;
  class HintRect;
  class PointerGrab;
  class View;
  class Workspace;

  // Moving a window with a held button, or along with a client's data drag, from the press to its drop. The window's
  // own state is only changed at the drop, so a transition the window refuses (a fullscreen window cannot be pinned)
  // cannot strand it outside the layout.
  class WindowMove {
  public:
    struct Options {
      bool deferUntilThreshold = false;
      // Started on a title bar (Umbriel's or the client's), which `title_bar_pan` lets pan the strip.
      bool titleBar = false;
      // A Mod-drag on a tab carries its whole group.
      bool carryTabGroup = false;
    };

    WindowMove(PointerGrab& grab, Cursor& cursor, SessionContext session, InputTargets targets, HintRect& hint);

    WindowMove(const WindowMove&) = delete;
    WindowMove& operator=(const WindowMove&) = delete;

    // Takes hold of a window that may be moved, or that refuses it at the drag threshold.
    void begin(View& view, const Options& options);
    // The move was announced: lifts the window unless it waits for the drag threshold.
    void present();
    // The move started at a press the client received earlier.
    void startFrom(double x, double y);
    // A client's data drag moves the window, held at this point of it.
    void carryAlong(double offsetX, double offsetY, bool tileOnDrop);

    View* view() const { return m_state ? m_state->view : nullptr; }
    PointerHold::State hold() const;
    bool carriedByClient() const { return m_state && m_state->toplevelDrag; }
    // Lifted, and dropping now puts the window into a layout.
    bool landsInLayout() const { return m_state && !m_state->pending && m_state->target == Target::Tiled; }

    // Still waiting for the drag threshold.
    bool pending() const { return m_state && m_state->pending; }
    bool pastThreshold() const;
    // A title bar move that crossed the drag threshold along the scrolling axis pans the strip instead.
    struct TitleBarPan {
      Workspace* workspace = nullptr;
      double dx = 0;
      double dy = 0;
    };
    std::optional<TitleBarPan> titleBarPan() const;
    // The window's `block_move` rule refuses the move. It stays pending until its release, no longer able to pan.
    bool refuse();
    // Take the window out of the layout and into the drag presentation, once the pointer has committed to the drag.
    void lift();
    // The pointer moved: carries the window along and resolves where it would land.
    void motion();

    // A press of the free mouse button changes what the drop does (input.window_drag_toggle).
    void toggleTarget();
    void updateDropTarget();
    void refreshDropZone();

    void drop();
    // Ends in two steps, around telling windows that the button let go of them.
    void end();
    // Puts the window, and tiles that moved for it, back where an ending without a drop leaves them.
    void restore();
    void hidePreviews();
    // A hidden tab that goes away leaves the lifted group.
    void forgetTab(const View* view);

  private:
    enum class Target : uint8_t { Tiled, Floating, Pinned };
    struct State {
      View* view = nullptr;
      double offsetX = 0;
      double offsetY = 0;
      Target target = Target::Tiled;
      // Stacking workspace moves commit each pointer position instead of holding a layout slot until release.
      bool stackingLayout = false;
      // Where a pin toggle sends the window when it turns pinning off: back to
      // the layout when that is where the window was pinned from, otherwise
      // floating.
      Target unpinned = Target::Tiled;
      // Layout bookkeeping for a drop back into the strip. It survives a
      // retarget, so toggling out and back restores the source column width.
      Workspace* sourceWorkspace = nullptr;
      int sourceColumn = -1;
      int sourceRow = -1;
      std::optional<DropColumnWidth> sourceWidth;
      ColumnHeights sourceHeights;
      DropTarget drop;
      int preDragX = 0;
      int preDragY = 0;
      wlr_box preDragArea{};
      // Tiled and title bar moves wait for the drag threshold before taking over presentation.
      bool pending = true;
      double startX = 0;
      double startY = 0;
      // The pointer at the last drag physics update.
      double lastX = 0;
      double lastY = 0;
      // The view's drag physics took the grab; without it the drag makes no drag physics calls.
      bool physics = false;
      bool carryTabGroup = false;
      LiftedTabGroup tabGroup;
      bool titleBar = false;
      bool moveBlocked = false;
      bool toplevelDrag = false;
    };

    double x() const;
    double y() const;
    // The workspace a drag drops the window into: a scratchpad window's own, wherever the pointer is, else the active
    // workspace of the pointer's output.
    Workspace* destination(DesktopOutput* output) const;
    void follow();
    void showHint(DesktopOutput* output, const wlr_box& box);
    void hideHint();
    void clearDropZone();
    // Present the size the drop will land on, so the drag is already the right shape when it gets there.
    void retargetSize();
    // Move the window to the drag's target state. Best effort: the window may
    // refuse, and the drop places it by what it actually became.
    void applyTarget();
    void dropTiled();
    // `x`/`y` is where the drag left the window, captured before its state changed.
    void dropFloating(int x, int y);

    PointerGrab& m_grab;
    Cursor& m_cursor;
    SessionContext m_session;
    InputTargets m_targets;
    HintRect& m_hint;
    std::optional<State> m_state;
    // A move that ended, until restore() is done with it.
    std::optional<State> m_ended;
    DropZonePreview m_zone;
  };

} // namespace umbriel
