#pragma once
#include "input/client_cursor.h"
#include "input/drag_edge_scroll.h"
#include "input/hot_edge.h"
#include "input/pointer_grab.h"
#include "scene/ssd_frame_geometry.h"
#include "scene/surface_hit.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <wayland-server-core.h>

struct wlr_buffer;
struct wlr_cursor;
struct wl_event_source;
struct wlr_input_device;
struct wlr_output;
struct wlr_pointer_axis_event;
struct wlr_pointer_constraint_v1;
struct wlr_seat_client;
struct wlr_surface;
struct wlr_tablet;
struct wlr_tablet_tool;
struct wlr_tablet_tool_axis_event;
struct wlr_tablet_v2_tablet_tool;
struct wlr_xcursor_manager;

namespace umbriel {

  class LayerSurface;
  class Output;
  class Server;
  class View;
  class Workspace;
  struct Keybind;
  struct SceneHit;
  struct SsdFrameHit;

  // Logical pixels of pointer travel that turn a press into a window drag, on the desktop and on overview cards.
  inline constexpr double kDragThreshold = 20.0;

  class Cursor {
    enum class WindowDrag : uint8_t { Move, Resize };
    struct TabletToolState {
      Cursor* cursor = nullptr;
      wlr_tablet_tool* tool = nullptr;
      wlr_tablet_v2_tablet_tool* v2 = nullptr;
      // Deliver via wl_pointer instead of tablet-v2.
      bool emulating = false;
      bool tipDown = false;
      bool inProximity = false;
      // Last absolute position, 0..1.
      double x = 0;
      double y = 0;
      // Last tilt pair.
      double tiltX = 0;
      double tiltY = 0;
      wl_listener destroy{};
      wl_listener setCursor{};

      TabletToolState() = default;
      TabletToolState(const TabletToolState&) = delete;
      TabletToolState& operator=(const TabletToolState&) = delete;

      ~TabletToolState() {
        if (destroy.link.next != nullptr) {
          wl_list_remove(&destroy.link);
        }
        if (setCursor.link.next != nullptr) {
          wl_list_remove(&setCursor.link);
        }
      }
    };

  public:
    explicit Cursor(Server& server);
    ~Cursor();

    Cursor(const Cursor&) = delete;
    Cursor& operator=(const Cursor&) = delete;

    wlr_cursor* wlr() const { return m_cursor; }
    bool visible() const { return !m_cursorHidden; }
    // Re-sends the pointer to the cursor effect after outputs were added, moved or removed. wlr_cursor must have
    // clamped the pointer onto the new layout first.
    void handleOutputLayoutChange();
    wlr_xcursor_manager* xcursorManager() const { return m_xcursorManager; }
    PointerGrab& grab() { return m_grab; }
    const PointerGrab& grab() const { return m_grab; }
    enum class SelectionInput : uint8_t { Ready, WaitForRelease, Blocked };
    SelectionInput selectionInput() const;
    void beginSelection();
    void setInputCaptured(bool captured);
    void updateRegionCursor();

    void attachInputDevice(wlr_input_device* device);
    void forgetAbsoluteDevice(const wlr_input_device* device);
    void applyConfig();
    // Discard partial notches when compositor-owned wheel input changes context.
    void resetWheelAccumulation();
    // Data-device drags can scroll a scrolling workspace while held at its
    // primary-axis edge. Seat owns the drag lifecycle; Cursor owns its pointer
    // position and timer-driven motion.
    void handleDataDragStarted();
    void handleDataDragEnded();
    DragEdgeScroll& dragEdgeScroll() { return m_dragEdgeScroll; }
    ClientCursor& clientCursor() { return m_clientCursor; }
    const ClientCursor& clientCursor() const { return m_clientCursor; }
    // Shows a surface as the cursor unless the cursor is hidden; null shows none.
    void showSurface(wlr_surface* surface, int32_t hotspotX, int32_t hotspotY);
    void setXcursor(const char* name);
    void noteActivity();
    void hideCursor();
    // Drops every record of a view that is going away. A grab on it ends through PointerGrab::reset().
    void forgetView(const View* view);
    // Warp the cursor to a layout position and run the motion pipeline (pointer focus, xcursor, pointer-output
    // tracking, idle) without letting pointer crossing replace an explicit keyboard-focus choice. Output actions use it
    // so the cursor reaches the target monitor while the window the action focused keeps its focus.
    void warpToPreservingFocus(double lx, double ly);
    // Warp to the visible logical center of a view after flushing any pending tiled arrangement. The explicit focus
    // choice is preserved while the cursor crosses other surfaces on its way there.
    bool warpToView(View& view);
    // Where a view rests once pending arrangement settles, in layout coordinates.
    wlr_box viewTargetBox(View& view);
    void handleNewConstraint(wlr_pointer_constraint_v1* constraint);
    void clearConstraint();
    // A pointer constraint belongs to the keyboard-focused window; re-evaluate it
    // when that focus changes so a background game cannot trap the pointer.
    void syncConstraintWithKeyboardFocus();
    // Honor a wp_pointer_warp_v1 request from the client that has pointer focus on `surface`.
    void warpPointerForClient(wlr_surface* surface, wlr_seat_client* seatClient, double sx, double sy, uint32_t serial);
    // Recompute compositor cursor (mod-held resize/move affordance, or active grab).
    void refreshInteractiveCursor();
    // Re-resolve what lies under a stationary cursor on `output` once its content has settled, so the client under it
    // sees the pointer where it is drawn.
    void refreshPointerContents(const Output* output);
    // Hide immediately after a non-modifier key press when configured.
    void noteTyping();
    // A logical focus change can leave the pointer over a different window without crossing a scene boundary. Let the
    // next eligible pointer or tablet hover re-evaluate focus once.
    void invalidateHoverFocus() { m_hoverFocusInvalidated = true; }
    // With follows_mouse = "always", focus the window under a stationary pointer once the scene settles after a change
    // nobody aimed at a window: a workspace switch, a close, a layout command. Any later focus choice cancels it.
    void refocusAfterSceneChange();
    void cancelSceneRefocus() { m_sceneRefocusPending = false; }
    // Recheck the live scene and interaction state before a timed hover raise.
    View* hoverRaiseTarget() const;
    // A keyboard escape from confinement must wait for an actual pointer re-entry before hover can refocus it.
    void releaseRuleConfinement(View& view);
    // Shows a cursor of the compositor's own; null hands it back to the client.
    void setCompositorCursor(const char* name);
    // Runs the motion pipeline where the pointer already is, without letting it change keyboard focus.
    void replayMotion(uint32_t timeMsec);
    bool compositorOwnsCursor() const { return m_compositorOwnsCursor; }
#ifdef UMBRIEL_HARNESS
    struct RenderedCursorStateForTest {
      uint32_t textureWidth = 0;
      uint32_t textureHeight = 0;
      uint32_t renderWidth = 0;
      uint32_t renderHeight = 0;
    };

    std::optional<RenderedCursorStateForTest> renderedCursorStateForTest() const;
#endif

    // The only ways compositor code may change pointer focus. While a client holds an implicit grab (any button down,
    // no client drag) focus stays on the surface that received the press: wlroots drops its pressed-button bookkeeping
    // on every focus change, which would leave the client with a button held forever. An already focused surface
    // receives a motion instead, so a press never uses a position from before the surface moved under the cursor.
    void setPointerFocus(wlr_surface* surface, double sx, double sy, uint32_t timeMsec);
    void clearPointerFocus();
    // Clear pointer focus even while a client holds a button: a session lock
    // takes the seat away entirely, and a tablet handing a stroke back to
    // tablet-v2 must not leave the surface receiving doubled input.
    void clearPointerFocusOverridingGrab();

  private:
    bool pointerBusy() const;
    bool canCaptureInput() const;
    static void onMotion(wl_listener* listener, void* data);
    static void onMotionAbsolute(wl_listener* listener, void* data);
    static void onButton(wl_listener* listener, void* data);
    static void onAxis(wl_listener* listener, void* data);
    static void onFrame(wl_listener* listener, void* data);
    static void onConstraintSetRegion(wl_listener* listener, void* data);
    static void onConstraintDestroy(wl_listener* listener, void* data);
    static void onTouchDown(wl_listener* listener, void* data);
    static void onTouchUp(wl_listener* listener, void* data);
    static void onTouchMotion(wl_listener* listener, void* data);
    static void onTouchCancel(wl_listener* listener, void* data);
    static void onTouchFrame(wl_listener* listener, void* data);
    static void onTabletToolAxis(wl_listener* listener, void* data);
    static void onTabletToolProximity(wl_listener* listener, void* data);
    static void onTabletToolTip(wl_listener* listener, void* data);
    static void onTabletToolButton(wl_listener* listener, void* data);
    static void onToolDestroy(wl_listener* listener, void* data);
    static void onToolSetCursor(wl_listener* listener, void* data);

    void handleMotion(void* data);
    void handleMotionAbsolute(void* data);
    void handleButton(void* data);
    void handleAxis(void* data);
    // Step through the tabs of the bar under the pointer by the wheel's notches. False when no bar that takes the
    // wheel is there.
    bool scrollTabBar(const wlr_pointer_axis_event* event, int orientation);
    // Run the title bar action for the wheel's notches. False when no title bar that takes the wheel is there.
    bool scrollTitleBar(const wlr_pointer_axis_event* event, bool up);
    // The window whose empty title bar space takes the wheel at the pointer, or null.
    View* titleBarWheelTarget() const;
    // Focus `target` and run a title bar gesture's action on it.
    void runTitleBarAction(View* target, const Keybind& bind);
    void handleFrame();
    void handleConstraintDestroy();
    void handleTouchDown(void* data);
    void handleTouchUp(void* data);
    void handleTouchMotion(void* data);
    void handleTouchCancel(void* data);
    void releaseEmulatedTouch(uint32_t timeMsec);
    void handleTouchFrame();
    void handleTabletToolAxis(void* data);
    void handleTabletToolProximity(void* data);
    void handleTabletToolTip(void* data);
    void handleTabletToolButton(void* data);

    void warpTo(double lx, double ly, bool allowFocusChange);
    void sendRelativeMotion(uint32_t timeMsec, double dx, double dy, double unaccelDx, double unaccelDy);
    void processMotion(
        uint32_t timeMsec, double oldX, double oldY, bool allowFocusChange = true, bool allowHotCorner = true
    );
    void processButton(const void* source, uint32_t timeMsec, uint32_t button, wl_pointer_button_state state);
    void dispatchButton(const void* source, uint32_t timeMsec, uint32_t button, wl_pointer_button_state state);
    // Button stages of dispatchButton, in order. A bool stage returns true when it handled the event and dispatch
    // stops.
    bool pressMouseBind(const void* source, uint32_t button);
    void releaseSsdButton();
    bool buttonDuringDataDrag(uint32_t timeMsec, uint32_t button, wl_pointer_button_state state);
    bool buttonInOverview(const void* source, uint32_t timeMsec, uint32_t button, wl_pointer_button_state state);
    void forgetSwitcherPresses(const void* source);
    void releaseButton(uint32_t timeMsec, uint32_t button);
    bool pressSsdFrame(uint32_t timeMsec, uint32_t button, std::optional<WindowDrag> drag, View** view);
    bool
    pressTabBar(uint32_t button, std::optional<WindowDrag> drag, wlr_surface* surface, View* view, LayerSurface* layer);
    bool pressWindowDrag(uint32_t timeMsec, uint32_t button, WindowDrag drag, View* view);
    void deliverPress(uint32_t timeMsec, uint32_t button, const SurfaceHit& target);
    void updatePointerOutput(bool allowFocusChange = true);
    // What viewAt found at a layout point, and the scene it was found in. A hit stays current while no scene update or
    // input change arrives, so anything that changes what viewAt finds must report one of them. A session lock, which
    // hides every window before it touches the scene, is checked on its own.
    // Pinned by the harness checks focus/hover_motion_burst and focus/column_move_hover.
    struct PointerHit {
      double x = 0;
      double y = 0;
      uint64_t sceneUpdates = 0;
      SurfaceHit surface;
      bool valid = false;
    };
    // Keeps what the cursor is over now as the last hit test.
    void rememberPointerHit(const SurfaceHit& surface);
    // The remembered hit at (x, y), if no scene update could have changed it since.
    [[nodiscard]] const PointerHit* currentPointerHit(const PointerHit& hit, double x, double y) const;
    // Refreshes `hit`, when given, if focusing changed the scene under the pointer. `origin`, when given, is what the
    // scene held before this motion, and spares the walk at the old position while it is still current.
    SurfaceHit hoverFocus(
        const SurfaceHit& pointed, double oldX, double oldY, SceneHit* hit = nullptr, const PointerHit* origin = nullptr
    );
    // Whether focus stays put while the pointer rests over `view`: a confinement the keyboard escaped, or a parent of
    // the focused transient (except after an explicit strip scroll revealed the parent).
    bool hoverKeepsFocus(View& view, bool afterStripScroll) const;
    void scheduleSceneRefocus();
    static void onSceneRefocusIdle(void* data);
    void applySceneRefocus();
    uint32_t hoverResizeEdges(View* view) const;
    // The window drag a press of `button` would start with the modifiers held now: a bound one, or the built-in
    // Mod+left and Mod+right.
    std::optional<WindowDrag> windowDragFor(uint32_t button) const;
    bool resizeDragReady() const;
    struct TiledEdgeHit {
      View* view = nullptr;
      uint32_t edges = 0;
      // The tile on the other side of a single edge, if any.
      View* across = nullptr;
    };
    // The tile and edges a plain drag at the pointer resizes, when tiled_edge_resize is on and the pointer is on a
    // tile's border or the gap beside it, uncovered, at an edge its layout can resize.
    std::optional<TiledEdgeHit> tiledEdgeAtPointer() const;
    bool pressTiledEdge(uint32_t timeMsec, uint32_t button);
    // `frameHit`, when given, is the title bar or border under the pointer, already resolved against the current scene.
    void updateInteractiveCursor(View* under, const std::optional<SsdFrameHit>* frameHit = nullptr);
    void restoreClientCursor();
    // True while a client owns an implicit pointer grab, which pins focus.
    bool pointerFocusPinned() const;
    // The pointer would land on a different surface or position than the focused client last saw.
    bool pointerContentsStale(const wlr_surface* surface, double sx, double sy) const;
    // Re-resolve pointer focus against the surface under the cursor.
    void refreshPointerFocus();
    static void onSceneUpdate(wl_listener* listener, void* data);
    static void onSceneInput(wl_listener* listener, void* data);
    void updateHideTimer();
    // Sends the pointer and its visibility to the cursor effect, only while one is active.
    void forwardEffectPointer() const;
    static int onHideTimer(void* data);
    void updateHotCorner();
    void cancelHotCorner();
    const Keybind* hotCornerAction(size_t* index = nullptr) const;
    static int onHotCornerTimer(void* data);
    bool inputBlocksHotZones() const;
    bool fullscreenBlocksHotZone(const Output* output) const;
    void updateHotEdge(double dx, double dy, double oldX, double oldY);
    DragEdgeScroll::Targets edgeScrollTargets() const;
    struct PointerPosition {
      double x;
      double y;
      bool operator==(const PointerPosition&) const = default;
    };
    struct LockedMotion {
      std::unordered_map<const wlr_input_device*, PointerPosition> positions;
      std::optional<PointerPosition> hintBeforeRelative;
      std::optional<PointerPosition> selectionOrigin;
    };
    struct ConstraintWatch {
      Cursor* cursor = nullptr;
      wlr_pointer_constraint_v1* constraint = nullptr;
      wl_listener setRegion{};
      wl_listener destroy{};
    };
    void handleConstraintWatchDestroy(ConstraintWatch* watch);
    void scheduleConstraintUpdate();
    static void onConstraintUpdateIdle(void* data);
    void setActiveConstraint(wlr_pointer_constraint_v1* constraint);
    void updateConstraintForSurface(wlr_surface* surface);
    bool constraintSurfaceActive() const;
    bool warpIntoConstraintRegion(wlr_pointer_constraint_v1* constraint);
    bool refreshPointerLock();
    std::optional<PointerPosition> constraintHintPosition(const wlr_pointer_constraint_v1* constraint) const;
    void warpToConstraintHint(wlr_pointer_constraint_v1* constraint);
    void rememberHintBeforeRelativeMotion();
    void sendLockedAbsoluteMotion(const wlr_input_device* device, uint32_t timeMsec, double lx, double ly);
    bool confineDelta(double* dx, double* dy) const;
    // Surface-local units per layout unit in `surface`: above 1 for an X11 window drawn at native resolution.
    double surfaceScale(wlr_surface* surface) const;
    bool ruleConstraintApplies(View& view) const;
    bool ruleConstraintEligible(View& view) const;
    // Layout box the focused window's confine_pointer rule holds the pointer in, while the pointer is in it.
    std::optional<wlr_box> ruleConfinementBounds() const;
    void confineRuleDelta(double* dx, double* dy);
    TabletToolState* toolState(wlr_tablet_tool* tool);
    void setToolEmulating(TabletToolState* state, bool emulating);
    void processTabletMotion(
        uint32_t timeMsec, TabletToolState* state, wlr_tablet* tablet, const wlr_tablet_tool_axis_event* axis
    );

    Server* m_server = nullptr;
    wlr_cursor* m_cursor = nullptr;
    wlr_xcursor_manager* m_xcursorManager = nullptr;
    wlr_xcursor_manager* m_activeXcursorManager = nullptr;
    std::string m_xcursorTheme;
    std::string m_activeXcursorName;
    int m_xcursorSize = 0;
    wlr_pointer_constraint_v1* m_activeConstraint = nullptr;
    std::unordered_map<wlr_pointer_constraint_v1*, std::unique_ptr<ConstraintWatch>> m_constraintWatches;
    LockedMotion m_lockedMotion;
    // A stable map ID preserves keyboard escape when a focus-sensitive rule stops matching, without retaining a
    // View pointer across unmap. Reloading config retires the escape so disabled rules cannot affect native input.
    std::string m_ruleConfinementView;
    uint64_t m_ruleConfinementGeneration = 0;

    PointerGrab m_grab;
    // Last layout output under the pointer; crossing heads updates seat focus like workspace switch.
    wlr_output* m_pointerOutput = nullptr;
    double m_wheelAccum[2]{};
    // The partial notch over m_titleBarWheelView's title bar; it counts only while that view is set.
    double m_titleBarWheelAccum = 0.0;
    View* m_titleBarWheelView = nullptr;
    // Presses consumed by config binds or ignored during an interactive move;
    // their release is swallowed too, even if the grab ended first.
    std::vector<uint32_t> m_swallowedButtons;
    // A switcher press can outlive the switcher. Keep its release away from selectors (overview/window_switcher).
    std::vector<std::pair<const void*, uint32_t>> m_switcherPresses;
    PointerClick m_lastTiledEdgeClick;
    struct SsdButtonPress {
      View* view = nullptr;
      SsdFramePart part = SsdFramePart::None;
    } m_ssdButtonPress;
    View* m_ssdHoverView = nullptr;
    std::vector<std::unique_ptr<TabletToolState>> m_tools;
    bool m_hoverFocusInvalidated = false;
    // The window the pointer was over at the last hover decision. Sloppy hover refreshes only when another window is
    // under the pointer now.
    View* m_hoverView = nullptr;
    bool m_sceneRefocusPending = false;
    wl_event_source* m_sceneRefocusIdle = nullptr;
    wl_event_source* m_constraintUpdateIdle = nullptr;
    bool m_compositorOwnsCursor = false;
    bool m_cursorHidden = false;
    bool m_placedOnOutput = false;
    std::string m_compositorCursorName;
    ClientCursor m_clientCursor;
    DragEdgeScroll m_dragEdgeScroll;
    wl_event_source* m_hideTimer = nullptr;
    wl_event_source* m_hotCornerTimer = nullptr;
    bool m_hotCornerPending = false;
    bool m_hotCornerTriggered = false;
    size_t m_hotCornerIndex = 4;
    HotEdgeAccumulator m_hotEdge;

    wl_listener m_motion{};
    wl_listener m_motionAbsolute{};
    wl_listener m_button{};
    wl_listener m_axis{};
    wl_listener m_frame{};
    wl_listener m_touchDown{};
    wl_listener m_touchUp{};
    wl_listener m_touchMotion{};
    wl_listener m_touchCancel{};
    wl_listener m_touchFrame{};
    // Touch point being delivered as wl_pointer to a surface without wl_touch; its address is the button source.
    std::optional<int32_t> m_touchEmulatedId;
    wl_listener m_tabletToolAxis{};
    wl_listener m_tabletToolProximity{};
    wl_listener m_tabletToolTip{};
    wl_listener m_tabletToolButton{};
    // Counts visual updates and input-only changes anywhere in the scene. A hit test result stays valid while this does
    // not move.
    uint64_t m_sceneUpdates = 0;
    wl_listener m_sceneUpdate{};
    wl_listener m_sceneInput{};
    // The last pointer hit test, reused for the next motion's old position and for frames where only the cursor moved.
    PointerHit m_pointerHit;
  };

} // namespace umbriel
