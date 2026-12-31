#pragma once
#include "core/session_context.h"
#include "input/cursor_image.h"
#include "input/drag_edge_scroll.h"
#include "input/dwell_input.h"
#include "input/frame_controls.h"
#include "input/hit_rules.h"
#include "input/hot_zones.h"
#include "input/hover_focus.h"
#include "input/input_path.h"
#include "input/input_targets.h"
#include "input/pointer_buttons.h"
#include "input/pointer_constraints.h"
#include "input/pointer_focus.h"
#include "input/pointer_grab.h"
#include "input/pointer_hit.h"
#include "input/tablet_tools.h"
#include "input/tiled_edges.h"
#include "input/touch_points.h"
#include "input/wheel_input.h"
#include "scene/scene_context.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <wayland-server-core.h>

struct wlr_cursor;
struct wlr_input_device;
struct wlr_pointer_button_event;
struct wlr_pointer_motion_absolute_event;
struct wlr_pointer_motion_event;
struct wlr_seat_client;
struct wlr_surface;
struct wlr_xcursor_manager;

namespace umbriel {

  class DesktopOutput;
  class Gestures;
  class View;
  struct SsdFrameHit;
  enum class SelectionInput : uint8_t;

  // The one pointer that mice, touchpads, tablet tools and emulated touches move. Routes its motion and buttons to the
  // grab that runs, the overview or the window underneath, and owns the parts that keep state of their own.
  class Cursor {
  public:
    struct Hooks {
      // A modal overlay of the compositor's own is up.
      std::function<bool()> modalVisible;
      // A client waits for the user to approve something.
      std::function<bool()> approvalPending;
      // The grab on the seat is a menu's.
      std::function<bool()> popupGrabbed;
      PointerButtons::Hooks buttons;
      // Surface units per layout unit: above 1 for an X11 window drawn at native resolution.
      std::function<double(wlr_surface*)> surfaceScale;
      // Whether a surface belongs to the X server.
      std::function<bool(const wlr_surface*)> fromXwayland;
      // A new cursor theme was loaded. The previous manager's images are gone once this returns.
      std::function<void(wlr_xcursor_manager*)> themeChanged;
    };

    Cursor(
        SessionContext session, SceneContext scene, InputTargets targets, InputPath path, Gestures& gestures,
        Hooks hooks
    );
    ~Cursor();

    Cursor(const Cursor&) = delete;
    Cursor& operator=(const Cursor&) = delete;

    wlr_cursor* wlr() const { return m_cursor.get(); }

    CursorImage& image() { return m_image; }
    const CursorImage& image() const { return m_image; }
    PointerHit& lastHit() { return m_lastHit; }
    PointerConstraints& constraints() { return m_constraints; }
    const PointerConstraints& constraints() const { return m_constraints; }
    PointerFocus& focus() { return m_focus; }
    HoverFocus& hover() { return m_hover; }
    HotZones& hotZones() { return m_hotZones; }
    PointerGrab& grab() { return m_grab; }
    DragEdgeScroll& dragEdgeScroll() { return m_dragEdgeScroll; }
    FrameControls& frameControls() { return m_frameControls; }
    WheelInput& wheel() { return m_wheel; }
    PointerButtons& buttons() { return m_buttons; }
    DwellInput& dwell() { return m_dwell; }
    TabletTools& tabletTools() { return m_tabletTools; }

    void applyConfig();
    void attachInputDevice(wlr_input_device* device);
    void forgetAbsoluteDevice(const wlr_input_device* device);
    // Drops every record of a view that is going away. A grab on it ends through PointerGrab::reset().
    void forgetView(const View* view);
    // Re-sends the pointer to the cursor effect after outputs were added, moved or removed. wlr_cursor must have
    // clamped the pointer onto the new layout first.
    void handleOutputLayoutChange();

    // Whether a screenshot selection can take the pointer and keyboard now.
    SelectionInput selectionInput() const;
    void beginSelection();
    void updateRegionCursor();
    // An input capture takes the pointer away, or gives it back.
    void setInputCaptured(bool captured);

    // Data-device drags can scroll a scrolling workspace while held at its
    // primary-axis edge. Seat owns the drag lifecycle.
    void handleDataDragStarted();
    void handleDataDragEnded();

    // The pointer was used: shows the cursor again.
    void noteActivity();
    // Warp the cursor to a layout position and run the motion pipeline (pointer focus, xcursor, pointer-output
    // tracking, idle) without letting pointer crossing replace an explicit keyboard-focus choice. Output actions use it
    // so the cursor reaches the target monitor while the window the action focused keeps its focus.
    void warpToPreservingFocus(double lx, double ly);
    // Warp to the visible logical center of a view after flushing any pending tiled arrangement. The explicit focus
    // choice is preserved while the cursor crosses other surfaces on its way there.
    bool warpToView(View& view);
    // Where a view rests once pending arrangement settles, in layout coordinates.
    wlr_box viewTargetBox(View& view);
    // Honor a wp_pointer_warp_v1 request from the client that has pointer focus on `surface`.
    void warpPointerForClient(wlr_surface* surface, wlr_seat_client* seatClient, double sx, double sy, uint32_t serial);
    // The pointer was warped without going through the motion pipeline.
    void noteWarp();

    // Recompute compositor cursor (mod-held resize/move affordance, or active grab).
    void refreshInteractiveCursor();
    // Re-resolve what lies under a stationary cursor on `output` once its content has settled, so the client under it
    // sees the pointer where it is drawn.
    void refreshPointerContents(const DesktopOutput* output);
    // Nothing holds, hides or owns the pointer, so what lies under it may take focus.
    bool rests() const;
    // Recheck the live scene and interaction state before a timed hover raise.
    View* hoverRaiseTarget() const;
    // A keyboard escape from confinement must wait for an actual pointer re-entry before hover can refocus it.
    void releaseRuleConfinement(View& view);
    // The tile and edges a plain drag at the pointer resizes, when tiled_edge_resize is on.
    std::optional<TiledEdges::Hit> tiledEdge() const;

    struct Motion {
      double oldX = 0;
      double oldY = 0;
      bool allowFocusChange = true;
      bool allowHotCorner = true;
    };
    // The pointer has moved here from an old position.
    void processMotion(uint32_t timeMsec, const Motion& motion);
    // Runs the motion pipeline where the pointer already is, without letting it change keyboard focus.
    void replayMotion(uint32_t timeMsec);

    // Sends the pointer and its visibility to the cursor effect, only while one is active.
    void forwardEffectPointer() const;
    // Surface-local units per layout unit in `surface`: above 1 for an X11 window drawn at native resolution.
    double surfaceScale(wlr_surface* surface) const { return m_hooks.surfaceScale(surface); }
    // Where a layout point lies on `surface`, whether or not it is on top there.
    std::optional<SurfacePoint> surfacePointAt(wlr_surface* surface, double lx, double ly) const;
#ifdef UMBRIEL_HARNESS
    struct RenderedCursorStateForTest {
      uint32_t textureWidth = 0;
      uint32_t textureHeight = 0;
      uint32_t renderWidth = 0;
      uint32_t renderHeight = 0;
    };

    std::optional<RenderedCursorStateForTest> renderedCursorStateForTest() const;
#endif

  private:
    static void onMotion(wl_listener* listener, void* data);
    static void onMotionAbsolute(wl_listener* listener, void* data);
    static void onButton(wl_listener* listener, void* data);
    static void onAxis(wl_listener* listener, void* data);
    static void onFrame(wl_listener* listener, void* data);

    void handleMotion(const wlr_pointer_motion_event& event);
    void handleMotionAbsolute(const wlr_pointer_motion_absolute_event& event);
    void handleButton(const wlr_pointer_button_event& event);
    void handleFrame();

    bool pointerBusy() const;
    bool canCaptureInput() const;
    void warpTo(double lx, double ly, bool allowFocusChange);
    // Overview owns motion while it is up: cards follow a drag, panels keep passthrough, and the inert desktop
    // underneath never receives enter, motion or hover focus.
    void moveInOverview(uint32_t timeMsec, const Motion& motion);
    void moveOnDesktop(uint32_t timeMsec, const Motion& motion);
    void refreshDragContents();
    // `frameHit`, when given, is the title bar or border under the pointer, already resolved against the current scene.
    void updateInteractiveCursor(View* under, const std::optional<SsdFrameHit>* frameHit = nullptr);
    void showResizeCursor(uint32_t edges);

    struct Destroy {
      void operator()(wlr_cursor* cursor) const;
    };

    SessionContext m_session;
    SceneContext m_scene;
    InputTargets m_targets;
    InputPath m_path;
    Gestures& m_gestures;
    Hooks m_hooks;
    // Outlives the parts below, which listen to it.
    std::unique_ptr<wlr_cursor, Destroy> m_cursor;
    CursorImage m_image;
    PointerHit m_lastHit;
    PointerConstraints m_constraints;
    PointerFocus m_focus;
    HoverFocus m_hover;
    HotZones m_hotZones;
    TiledEdges m_tiledEdges;
    PointerGrab m_grab;
    DragEdgeScroll m_dragEdgeScroll;
    FrameControls m_frameControls;
    WheelInput m_wheel;
    PointerButtons m_buttons;
    DwellInput m_dwell;
    TouchPoints m_touchPoints;
    TabletTools m_tabletTools;
    bool m_placedOnOutput = false;

    wl_listener m_motion{};
    wl_listener m_motionAbsolute{};
    wl_listener m_button{};
    wl_listener m_axis{};
    wl_listener m_frame{};
  };

} // namespace umbriel
