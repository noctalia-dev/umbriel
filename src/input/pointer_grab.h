#pragma once

#include "config/window_region.h"
#include "workspace/drop_target.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <variant>

struct wl_event_source;
struct wlr_seat_client;

namespace umbriel {

  class Cursor;
  class Layout;
  class DesktopOutput;
  class Server;
  class View;
  class Workspace;
  struct ResizeGrab;

  // One press on a window, remembered to recognize the second click of a double-click.
  struct PointerClick {
    uint32_t timeMsec = 0;
    double x = 0;
    double y = 0;
    View* view = nullptr;
  };

  // What a held button does to a window or its strip: a move, a resize, a pan, or a press still waiting to become one.
  // Owns the operation from its press until its release, cancellation, or the loss of its target. Cursor feeds it
  // motion and buttons.
  class PointerGrab {
  public:
    PointerGrab(Server& server, Cursor& cursor);
    ~PointerGrab();

    PointerGrab(const PointerGrab&) = delete;
    PointerGrab& operator=(const PointerGrab&) = delete;

    bool isPassthrough() const;
    // Physical button that owns the operation, 0 without one.
    uint32_t button() const { return m_button; }
    View* grabbedView() const;
    // A window move, running or still held below the drag threshold.
    bool isMove() const;
    // True while `view` is under an interactive move and spans outputs
    // unclipped. Layout code must not re-clip it during the drag.
    bool isDraggingView(const View* view) const;
    // True while an interactive move will drop its window back into the tiled
    // layout, so layout-directed input (wheel scrolling, insert hints) applies
    // to the drag.
    bool isDraggingIntoLayout() const;
    // Pending presses do not own geometry until they become an actual resize.
    bool isResizingView(const View* view) const;
    // A tiled resize updates every view in its workspace without size
    // animations trailing the pointer.
    bool isResizingWorkspace(const Workspace* workspace) const;
    // A tiled resize started by dragging an edge without the modifier.
    bool isEdgeResizingWorkspace(const Workspace* workspace) const;
    // The edges a resize, or a press waiting to become one, takes. 0 for anything else.
    uint32_t resizeEdges() const;
    View* toplevelDragView() const { return m_toplevelDrag ? grabbedView() : nullptr; }

    struct MoveOptions {
      bool deferUntilThreshold = false;
      // Started on a title bar (Umbriel's or the client's), which `title_bar_pan` lets pan the strip.
      bool titleBar = false;
      // A Mod-drag on a tab carries its whole group.
      bool carryTabGroup = false;
    };
    // A `block_move` window refuses the move here, or at the drag threshold with `deferUntilThreshold`.
    bool beginMove(View* view, uint32_t button, MoveOptions options);
    // An edge drag takes `edges` as Cursor::tiledEdgeAtPointer resolved them.
    bool beginResize(View* view, uint32_t edges, uint32_t button, bool edgeDrag = false);
    // Holds a press that becomes a resize of `edges` once the pointer leaves the click's slop.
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

    // Records the press a client received. A move it requests later starts from there.
    void notePress(uint32_t button, uint32_t serial);
    void noteRelease(uint32_t button);
    // Each records a click and returns true when it completes a double-click on `view`. A drag in between ends the
    // pair. With `pair` false the click only starts one.
    bool titleBarClick(uint32_t timeMsec, View* view, bool pair);
    void forgetTitleBarClick() { m_lastTitleBarClick = {}; }
    bool modRightClick(uint32_t timeMsec, View* view);

  private:
    struct PassthroughGrab {};
    // What the drop does with the dragged window. A press of the free mouse
    // button retargets it (input.window_drag_toggle). The window's own state is
    // only changed at the drop, so a transition the window refuses (a
    // fullscreen window cannot be pinned) cannot strand it outside the layout.
    enum class DragTarget : uint8_t { Tiled, Floating, Pinned };
    struct MoveGrab {
      View* view = nullptr;
      double offsetX = 0;
      double offsetY = 0;
      DragTarget target = DragTarget::Tiled;
      // Stacking workspace moves commit each pointer position instead of holding a layout slot until release.
      bool stackingLayout = false;
      // Where a pin toggle sends the window when it turns pinning off: back to
      // the layout when that is where the window was pinned from, otherwise
      // floating.
      DragTarget unpinned = DragTarget::Tiled;
      // Layout bookkeeping for a drop back into the strip. It survives a
      // retarget, so toggling out and back restores the source column width.
      Workspace* sourceWorkspace = nullptr;
      int sourceColumn = -1;
      int sourceRow = -1;
      std::optional<DropColumnWidth> sourceWidth;
      ColumnHeights sourceHeights;
      DropTarget drop;
      std::optional<WindowRegion> region;
      DesktopOutput* regionOutput = nullptr;
      int preDragX = 0;
      int preDragY = 0;
      wlr_box preDragArea{};
      DesktopOutput* dwellOutput = nullptr;
      uint32_t dwellEdges = 0;
      bool dwellReady = false;
      // Tiled and title bar moves wait for the drag threshold before taking over presentation.
      bool pending = true;
      double startX = 0;
      double startY = 0;
      // The pointer at the last drag physics update.
      double lastX = 0;
      double lastY = 0;
      // The view's drag physics took the grab; without it the drag makes no drag physics calls.
      bool physics = false;
      // A Mod-drag on a tab carries its whole group.
      bool carryTabGroup = false;
      LiftedTabGroup tabGroup;
      // Started on a title bar (Umbriel's or the client's), which `title_bar_pan` lets pan the strip.
      bool titleBar = false;
      // The window's `block_move` rule refuses the move, so the grab never leaves pending.
      bool moveBlocked = false;
    };
    struct FloatingResizeGrab {
      View* view = nullptr;
      double offsetX = 0;
      double offsetY = 0;
      int geometryX = 0;
      int geometryY = 0;
      int geometryWidth = 0;
      int geometryHeight = 0;
      uint32_t edges = 0;
    };
    struct TiledResizeGrab {
      View* view = nullptr;
      Workspace* workspace = nullptr;
      double startX = 0;
      double startY = 0;
      uint32_t edges = 0;
      std::unique_ptr<ResizeGrab> session;
      // Started on a tile's edge without the modifier: grows the tile no further than one viewport, keeps its last
      // frame against the fixed edge, and slides it back over the space it opened at its start on release.
      bool edgeDrag = false;
    };
    struct ScrollDragGrab {
      uint32_t button = 0;
      double lastX = 0;
      double lastY = 0;
    };
    // A Mod+right-click, or a press on a maximized tile's edge, awaiting enough
    // pointer motion to become a resize. The real grab would drop the maximize
    // bookkeeping (scrolling clears the saved width fraction at grab start);
    // as a grab state the press still sits behind the release, swallow,
    // isPassthrough() and reset paths. The edges are the press point's, since
    // the thirds zones make them position-sensitive.
    struct PendingResizeGrab {
      View* view = nullptr;
      uint32_t button = 0;
      double startX = 0;
      double startY = 0;
      uint32_t edges = 0;
      // Where the edges were resolved; a layout or axis change invalidates them
      // (a floating press keeps nullptr: its edges are plain flags).
      Workspace* workspace = nullptr;
      Layout* layout = nullptr;
      // Passed to beginResize.
      bool edgeDrag = false;
    };
    using GrabState =
        std::variant<PassthroughGrab, MoveGrab, FloatingResizeGrab, TiledResizeGrab, PendingResizeGrab, ScrollDragGrab>;

    double x() const;
    double y() const;
    void processMove();
    void presentGrabbedViewSpanning();
    // Take the window out of the layout and into the drag presentation, once
    // the pointer has committed to the drag.
    void beginDrag(MoveGrab& grab);
    // Turn a pending title bar move that crossed the drag threshold along the scrolling axis into a strip pan.
    bool beginTitleBarScroll(const MoveGrab& grab, uint32_t timeMsec);
    void showMoveHint(DesktopOutput* output, const wlr_box& box);
    void hideMoveHint();
    void clearDropZonePreview();
    static int onDropZoneDwellTimer(void* data);
    // Present the size the drop will land on, so the drag is already the right
    // shape when it gets there.
    void retargetDragSize(MoveGrab& grab);
    void finishMove();
    // Move the window to the drag's target state. Best effort: the window may
    // refuse, and the drop places it by what it actually became.
    void applyDragTarget(const MoveGrab& grab);
    void finishTileMove();
    // `x`/`y` is where the drag left the window, captured before its state
    // changed.
    void finishFloatMove(int x, int y);
    void processResize();
    void processResizeTile();
    std::optional<uint32_t>
    clientPointerGrabButton(const View* view, wlr_seat_client* seatClient, uint32_t serial) const;

    Server* m_server = nullptr;
    Cursor& m_cursor;
    bool m_toplevelDrag = false;
    GrabState m_grab;
    uint32_t m_button = 0;
    wl_event_source* m_dropZoneDwellTimer = nullptr;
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
