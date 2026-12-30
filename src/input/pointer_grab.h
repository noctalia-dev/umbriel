#pragma once

#include "core/session_context.h"
#include "input/input_targets.h"
#include "input/strip_pan.h"
#include "input/window_move.h"
#include "input/window_resize.h"
#include "scene/hint_rect.h"
#include "view/floating.h"

#include <cstdint>
#include <optional>

struct wlr_seat_client;

namespace umbriel {

  class Cursor;
  class Gestures;
  class View;
  class Workspace;
  struct SceneContext;

  // Mod+right-click pairing and the motion threshold that promotes its deferred resize grab share one boundary: inside
  // it a press may still pair up, so no grab may run and drop the layout's maximize bookkeeping.
  inline constexpr uint32_t kDoubleClickMsec = 300;
  inline constexpr double kDoubleClickSlop = 8.0;

  // One press on a window, remembered to recognize the second click of a double-click.
  struct PointerClick {
    uint32_t timeMsec = 0;
    double x = 0;
    double y = 0;
    View* view = nullptr;

    // Whether a press on `other` now makes this one a double-click.
    bool pairs(uint32_t nowMsec, double nowX, double nowY, const View* other) const {
      const double dx = nowX - x;
      const double dy = nowY - y;
      return view == other
          && nowMsec - timeMsec <= kDoubleClickMsec
          && dx * dx + dy * dy <= kDoubleClickSlop * kDoubleClickSlop;
    }
  };

  // What a held button does to a window or its strip: a move, a resize, a pan, or a press still waiting to become one.
  // Runs one operation at a time from its press until its release, cancellation, or the loss of its target, and tells
  // windows and workspaces which one. Cursor feeds it motion and buttons.
  class PointerGrab {
  public:
    PointerGrab(
        Cursor& cursor, SessionContext session, const SceneContext& scene, InputTargets targets, Gestures& gestures
    );

    PointerGrab(const PointerGrab&) = delete;
    PointerGrab& operator=(const PointerGrab&) = delete;

    bool isPassthrough() const { return m_running == Operation::None; }
    // Physical button that owns the operation, 0 without one.
    uint32_t button() const { return m_button; }
    View* grabbedView() const;
    // A window move, running or still held below the drag threshold.
    bool isMove() const { return m_running == Operation::Move; }
    // True while an interactive move will drop its window back into the tiled
    // layout, so layout-directed input (wheel scrolling, insert hints) applies
    // to the drag.
    bool isDraggingIntoLayout() const { return isMove() && m_move.landsInLayout(); }
    // The edges a resize, or a press waiting to become one, takes. 0 for anything else.
    uint32_t resizeEdges() const { return m_running == Operation::Resize ? m_resize.edges() : 0; }
    bool resizesAroundCenter() const { return m_running == Operation::Resize && m_resize.aroundCenter(); }

    // A `block_move` window refuses the move here, or at the drag threshold with `deferUntilThreshold`.
    bool beginMove(View* view, uint32_t button, WindowMove::Options options);
    // An edge drag takes `edges` as Cursor::tiledEdge resolved them.
    bool beginResize(
        View* view, uint32_t edges, uint32_t button, bool edgeDrag = false,
        FloatingResizeMode mode = FloatingResizeMode::Edges
    );
    // Holds a press that becomes a resize of `edges`, or around a float's center without any, once the pointer leaves
    // the click's slop.
    void beginPendingResize(View* view, uint32_t edges, uint32_t button, bool edgeDrag = false);
    // Pan a scrolling strip while `button` stays held: `workspace`'s, or the one under the pointer when it is null.
    bool beginScroll(uint32_t button, Workspace* workspace = nullptr);
    // A null seat client is an X11 move/resize request, which carries no serial.
    void beginClientMove(View* view, wlr_seat_client* seatClient, uint32_t serial);
    void beginClientResize(View* view, wlr_seat_client* seatClient, uint32_t serial, uint32_t edges);
    // Moves a real window along with a client's data drag.
    void beginToplevelDrag(View* view, int x, int y, bool tileOnDrop);
    void finishToplevelDrag(bool place);

    // Each returns true when the grab took the event. A pan runs before the overview, everything else after it.
    bool scrollMotion(uint32_t timeMsec);
    bool motion(uint32_t timeMsec);
    bool releaseScroll(uint32_t timeMsec, uint32_t button);
    bool release();
    // Promote a deferred resize press to a real grab once the pointer is
    // about to leave the click's slop. Runs before the cursor moves so the grab
    // starts at the press-side position: beginResize derives its resize edges
    // and grab offsets from the pointer, and a jump-then-grab would propose the
    // wrong edges.
    void promotePendingResize(double nextX, double nextY);
    // The free main button changes what the drop does with the dragged window.
    void toggleDragTarget(uint32_t button);

    // Ends whatever runs without a drop.
    void reset();
    // A layout-mode reload can replace the layout that owns a tiled resize.
    void cancelStaleTiledResize();
    // End the pointer grabs whose meaning depends on the workspace axis before a
    // layout change: pointer strip scrolling and a tiled resize session. Move and
    // floating resize keep running.
    void cancelLayoutInteraction();
    // Re-resolves where a tiled drop would land after content moved under the pointer.
    void updateDropTarget();
    // Recheck a stationary drag when its workspace layout or drop-zone policy changes.
    void refreshDropZonePreview();
    void forgetView(const View* view);
    void forgetOutput(const DesktopOutput& output) { m_hint.forgetOutput(output); }
    // Tells windows and workspaces what the grab holds. Operations call it when that changes while they run.
    void publishHold();

    // Records the press a client received. A move it requests later starts from there.
    void notePress(uint32_t button, uint32_t serial);
    void noteRelease(uint32_t button);
    // Each records a click and returns true when it completes a double-click on `view`. A drag in between ends the
    // pair. With `pair` false the click only starts one.
    bool titleBarClick(uint32_t timeMsec, View* view, bool pair);
    void forgetTitleBarClick() { m_lastTitleBarClick = {}; }
    bool modRightClick(uint32_t timeMsec, View* view);

  private:
    enum class Operation : uint8_t { None, Move, Resize, Pan };

    double x() const;
    double y() const;
    void run(Operation operation, uint32_t button);
    // A move that has not lifted its window yet. Returns true while it stays that way.
    bool holdsBelowThreshold(uint32_t timeMsec);
    std::optional<uint32_t>
    clientPointerGrabButton(const View* view, wlr_seat_client* seatClient, uint32_t serial) const;

    Cursor& m_cursor;
    SessionContext m_session;
    InputTargets m_targets;
    // Where a dragged window will land.
    HintRect m_hint;
    WindowMove m_move;
    WindowResize m_resize;
    StripPan m_pan;
    Operation m_running = Operation::None;
    uint32_t m_button = 0;
    // Origin of the client-delivered press, tied to the implicit grab's serial so delayed move requests share its slop.
    struct ClientPointerPress {
      uint32_t button;
      uint32_t serial;
      double x;
      double y;
    };
    std::optional<ClientPointerPress> m_clientPointerPress;
    // Previous Mod+right-click, for the double-click that toggles maximize.
    PointerClick m_lastModRightClick;
    PointerClick m_lastTitleBarClick;
  };

} // namespace umbriel
