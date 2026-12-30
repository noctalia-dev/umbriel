#include "input/cursor.h"

#include "config/config.h"
#include "input/cursor_internal.h"
#include "input/event_time.h"
#include "input/gestures.h"
#include "input/hot_edge.h"
#include "input/input_capture.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "layout/layout.h"
#include "layout/scrolling.h"
#include "output/output.h"
#include "output/output_zoom.h"
#include "overview/overview.h"
#include "scene/presentation_coords.h"
#include "scene/ssd_frame.h"
#include "server/overlays.h"
#include "server/server.h"
#include "view/view.h"
#include "workspace/drop_target.h"
// clang-format off
#include <algorithm>
#include <cmath>
#include <linux/input-event-codes.h>
#include <utility>
#include "wlr.h"
// clang-format on
#include "workspace/workspace.h"
#include "xwayland/xwayland.h"

namespace umbriel {

  namespace {
    constexpr double kHotCornerExtent = 8.0;
    constexpr int kDataDragEdgeScrollTickMs = 16;
    constexpr uint32_t kDataDragEdgeScrollMaxElapsedMs = 50;

    // Application scroll multiplier for one axis event. Touchpads use `[input.touchpad] scroll_factor` times the
    // `touchpad_scroll_factor` rule of the window under the pointer; other libinput pointers use
    // `[input.mouse] scroll_factor`. Read per event so a reload applies on the next axis; unset values stay at 1.0.
    double appScrollFactor(wlr_pointer* pointer, bool vertical, View* view) {
      if (pointer == nullptr || !wlr_input_device_is_libinput(&pointer->base)) {
        return 1.0;
      }
      libinput_device* device = wlr_libinput_get_device_handle(&pointer->base);
      if (device == nullptr) {
        return 1.0;
      }
      const bool touchpad = libinput_device_config_tap_get_finger_count(device) != 0;
      const std::optional<Config::Input::Touchpad::ScrollFactor>& factor =
          touchpad ? config().input.touchpad.scrollFactor : config().input.mouse.scrollFactor;
      const double windowFactor = touchpad && view != nullptr ? view->touchpadScrollFactor() : 1.0;
      return windowFactor * (factor ? (vertical ? factor->vertical : factor->horizontal).value_or(1.0) : 1.0);
    }
  } // namespace

  namespace cursor_detail {
    // Panels (top/overlay) keep working inside the overview. Background- and bottom-layer surfaces are part of the
    // inert backdrop behind the filmstrip, so their clicks belong to the overview instead.
    bool overviewPassthroughLayer(const LayerSurface* layer) {
      if (layer == nullptr) {
        return false;
      }
      const uint32_t which = layer->layerSurface()->current.layer;
      return which == ZWLR_LAYER_SHELL_V1_LAYER_TOP || which == ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
    }

    bool isXdgPopupSurface(wlr_surface* surface) {
      return surface != nullptr && wlr_xdg_popup_try_from_wlr_surface(wlr_surface_get_root_surface(surface)) != nullptr;
    }

    // The tab bar slot under a layout point on that output's active workspace. A bar is compositor-drawn, so the scene
    // hit test never reports it: what the hit test did find wins when it sits above the bar. Windows, their popups, X11
    // menus, and top or overlay panels do; background and bottom layer surfaces, a wallpaper, lie below it.
    std::optional<TabHit> tabBarHitAt(
        Server& server, double lx, double ly, const wlr_surface* hitSurface, const View* hitView,
        const LayerSurface* hitLayer
    ) {
      const bool covered =
          hitView != nullptr || (hitLayer != nullptr ? overviewPassthroughLayer(hitLayer) : hitSurface != nullptr);
      if (covered) {
        return std::nullopt;
      }
      Output* output = server.outputs().at(lx, ly);
      WorkspaceGroup* group = output != nullptr ? output->workspaceGroup() : nullptr;
      Workspace* workspace = group != nullptr ? group->active() : nullptr;
      return workspace != nullptr ? workspace->tabs().tabAt(lx, ly) : std::nullopt;
    }

    // `scale` is the surface-local units per layout unit in `target`.
    bool surfaceLocalCoordinates(
        wlr_scene* scene, wlr_surface* target, double scale, double lx, double ly, double* sx, double* sy
    ) {
      if (target == nullptr) {
        return false;
      }

      struct SurfacePosition {
        wlr_surface* target;
        double x = 0;
        double y = 0;
        wlr_box clip{};
        bool found = false;
      } position{target};

      wlr_scene_node_for_each_buffer(
          &scene->tree.node,
          [](wlr_scene_buffer* buffer, int /*x*/, int /*y*/, void* data) {
            auto* position = static_cast<SurfacePosition*>(data);
            if (position->found) {
              return;
            }
            wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(buffer);
            if (sceneSurface != nullptr && sceneSurface->surface == position->target) {
              sceneNodePresentationCoords(&buffer->node, &position->x, &position->y);
              wlr_scene_surface_get_clip(sceneSurface, &position->clip);
              position->found = true;
            }
          },
          &position
      );

      if (!position.found) {
        return false;
      }
      // A clipped surface's buffer starts at the clip origin; add the clip back, as the scene hit test does, so motion
      // matches the coordinates the surface got on press.
      *sx = (lx - position.x + position.clip.x) * scale;
      *sy = (ly - position.y + position.clip.y) * scale;
      return true;
    }

  } // namespace cursor_detail

  using cursor_detail::isXdgPopupSurface;
  using cursor_detail::overviewPassthroughLayer;
  using cursor_detail::tabBarHitAt;

  Cursor::Cursor(Server& server) : m_server(&server) {
    m_cursor = wlr_cursor_create();
    wlr_cursor_attach_output_layout(m_cursor, m_server->outputs().layout());
    const Config::Input::Cursor& configured = config().input.cursor;
    m_xcursorTheme = configured.theme;
    m_xcursorSize = configured.size;
    m_xcursorManager =
        wlr_xcursor_manager_create(m_xcursorTheme.empty() ? nullptr : m_xcursorTheme.c_str(), m_xcursorSize);

    m_motion.notify = onMotion;
    wl_signal_add(&m_cursor->events.motion, &m_motion);
    m_motionAbsolute.notify = onMotionAbsolute;
    wl_signal_add(&m_cursor->events.motion_absolute, &m_motionAbsolute);
    m_button.notify = onButton;
    wl_signal_add(&m_cursor->events.button, &m_button);
    m_axis.notify = onAxis;
    wl_signal_add(&m_cursor->events.axis, &m_axis);
    m_frame.notify = onFrame;
    wl_signal_add(&m_cursor->events.frame, &m_frame);

    m_touchDown.notify = onTouchDown;
    wl_signal_add(&m_cursor->events.touch_down, &m_touchDown);
    m_touchUp.notify = onTouchUp;
    wl_signal_add(&m_cursor->events.touch_up, &m_touchUp);
    m_touchMotion.notify = onTouchMotion;
    wl_signal_add(&m_cursor->events.touch_motion, &m_touchMotion);
    m_touchCancel.notify = onTouchCancel;
    wl_signal_add(&m_cursor->events.touch_cancel, &m_touchCancel);
    m_touchFrame.notify = onTouchFrame;
    wl_signal_add(&m_cursor->events.touch_frame, &m_touchFrame);

    m_tabletToolAxis.notify = onTabletToolAxis;
    wl_signal_add(&m_cursor->events.tablet_tool_axis, &m_tabletToolAxis);
    m_tabletToolProximity.notify = onTabletToolProximity;
    wl_signal_add(&m_cursor->events.tablet_tool_proximity, &m_tabletToolProximity);
    m_tabletToolTip.notify = onTabletToolTip;
    wl_signal_add(&m_cursor->events.tablet_tool_tip, &m_tabletToolTip);
    m_tabletToolButton.notify = onTabletToolButton;
    wl_signal_add(&m_cursor->events.tablet_tool_button, &m_tabletToolButton);

    m_clientCursorOwnerDestroy.notify = onClientCursorOwnerDestroy;
    m_clientCursorOwnerDestroy.link.next = nullptr;
    m_clientCursorDestroy.notify = onClientCursorDestroy;
    m_clientCursorDestroy.link.next = nullptr;
    m_clientCursorClientCommit.notify = onClientCursorClientCommit;
    m_clientCursorClientCommit.link.next = nullptr;
    m_clientCursorCommit.notify = onClientCursorCommit;
    m_clientCursorCommit.link.next = nullptr;
    // Without the watch, no hit test can be known to be current: every lookup walks the scene.
    m_sceneUpdate.notify = onSceneUpdate;
    if (!wlr_scene_node_add_update_listener(&m_server->scene()->tree.node, &m_sceneUpdate)) {
      m_sceneUpdate.link.next = nullptr;
    }
    m_sceneInput.notify = onSceneInput;
    if (!wlr_scene_node_add_input_listener(&m_server->scene()->tree.node, &m_sceneInput)) {
      m_sceneInput.link.next = nullptr;
    }
    updateHideTimer();
  }

  Cursor::~Cursor() {
    if (m_dropZoneDwellTimer != nullptr) {
      wl_event_source_remove(m_dropZoneDwellTimer);
    }
    if (m_dataDragEdgeScrollTimer != nullptr) {
      wl_event_source_remove(m_dataDragEdgeScrollTimer);
    }
    if (m_hotCornerTimer != nullptr) {
      wl_event_source_remove(m_hotCornerTimer);
    }
    if (m_hideTimer != nullptr) {
      wl_event_source_remove(m_hideTimer);
    }
    if (m_sceneRefocusIdle != nullptr) {
      wl_event_source_remove(m_sceneRefocusIdle);
    }
    if (m_constraintUpdateIdle != nullptr) {
      wl_event_source_remove(m_constraintUpdateIdle);
    }
    for (const auto& [_, watch] : m_constraintWatches) {
      wl_list_remove(&watch->setRegion.link);
      wl_list_remove(&watch->destroy.link);
    }
    m_constraintWatches.clear();
    if (m_clientCursorOwnerDestroy.link.next != nullptr) {
      wl_list_remove(&m_clientCursorOwnerDestroy.link);
    }
    if (m_clientCursorDestroy.link.next != nullptr) {
      wl_list_remove(&m_clientCursorDestroy.link);
    }
    if (m_clientCursorClientCommit.link.next != nullptr) {
      wl_list_remove(&m_clientCursorClientCommit.link);
    }
    if (m_clientCursorCommit.link.next != nullptr) {
      wl_list_remove(&m_clientCursorCommit.link);
    }
    if (m_sceneUpdate.link.next != nullptr) {
      wl_list_remove(&m_sceneUpdate.link);
    }
    if (m_sceneInput.link.next != nullptr) {
      wl_list_remove(&m_sceneInput.link);
    }
    wl_list_remove(&m_motion.link);
    wl_list_remove(&m_motionAbsolute.link);
    wl_list_remove(&m_button.link);
    wl_list_remove(&m_axis.link);
    wl_list_remove(&m_frame.link);
    wl_list_remove(&m_touchDown.link);
    wl_list_remove(&m_touchUp.link);
    wl_list_remove(&m_touchMotion.link);
    wl_list_remove(&m_touchCancel.link);
    wl_list_remove(&m_touchFrame.link);
    wl_list_remove(&m_tabletToolAxis.link);
    wl_list_remove(&m_tabletToolProximity.link);
    wl_list_remove(&m_tabletToolTip.link);
    wl_list_remove(&m_tabletToolButton.link);
    wlr_cursor_destroy(m_cursor);
    wlr_xcursor_manager_destroy(m_xcursorManager);
  }

  void Cursor::attachInputDevice(wlr_input_device* device) { wlr_cursor_attach_input_device(m_cursor, device); }
  void Cursor::resetWheelAccumulation() {
    m_wheelAccum[0] = m_wheelAccum[1] = 0;
    m_titleBarWheelView = nullptr;
  }

  void Cursor::handleDataDragStarted() {
    m_server->focus().notePointerHover(nullptr);
    updateDataDragEdgeScroll();
  }
  void Cursor::handleDataDragEnded() {
    cancelDataDragEdgeScroll();
    m_server->screenshots().resumeSelection();
  }

  void Cursor::applyConfig() {
    const Config::Input::Cursor& configured = config().input.cursor;
    updateHideTimer();
    cancelHotCorner();
    updateHotCorner();
    m_hotEdge.reset();
    if (configured.theme == m_xcursorTheme && configured.size == m_xcursorSize) {
      return;
    }

    wlr_xcursor_manager* manager =
        wlr_xcursor_manager_create(configured.theme.empty() ? nullptr : configured.theme.c_str(), configured.size);
    if (manager == nullptr) {
      return;
    }

    wlr_xcursor_manager* oldManager = m_xcursorManager;
    m_xcursorManager = manager;
    m_xcursorTheme = configured.theme;
    m_xcursorSize = configured.size;

    const bool hasXwaylandClientCursor = m_clientCursorFromXwayland && m_clientCursorSurface != nullptr;
    if (hasXwaylandClientCursor) {
      if (const std::optional<std::string> match = matchXwaylandCursor()) {
        m_clientCursorShape = *match;
      } else {
        m_clientCursorShape.clear();
      }
    }

    if (m_compositorOwnsCursor) {
      setXcursor(m_compositorCursorName.c_str());
    } else if (hasXwaylandClientCursor) {
      applyClientCursor();
    } else if (m_activeXcursorManager == oldManager) {
      setXcursor(m_activeXcursorName.c_str());
    } else if (m_server->seat()->wlr()->pointer_state.focused_surface == nullptr) {
      setXcursor("default");
    }
    if (hasXwaylandClientCursor && !m_clientCursorShape.empty()) {
      finishClientCursorFrame();
    }
    // Xwayland's default cursor is a buffer of the manager's image, so it moves over before the old manager dies.
    if (Xwayland* xwayland = m_server->xwayland()) {
      xwayland->applyCursor(manager);
    }
    wlr_xcursor_manager_destroy(oldManager);
  }

  void Cursor::noteActivity() {
    if (InputCapture* capture = m_server->inputCapture(); capture != nullptr && (capture->capabilities() & 2U) != 0) {
      return;
    }
    if (m_cursorHidden) {
      m_cursorHidden = false;
      forwardEffectPointer();
      if (m_compositorOwnsCursor) {
        setXcursor(m_compositorCursorName.c_str());
        refreshPointerFocus();
      } else {
        restoreClientCursor();
      }
    }
    updateHideTimer();
  }

  void Cursor::noteTyping() {
    if (config().input.cursor.hideWhenTyping) {
      hideCursor();
    }
  }

  void Cursor::updateHideTimer() {
    const int timeoutMs = config().input.cursor.hideTimeoutMs;
    if (timeoutMs == 0) {
      if (m_hideTimer != nullptr) {
        wl_event_source_timer_update(m_hideTimer, 0);
      }
      if (m_cursorHidden) {
        m_cursorHidden = false;
        forwardEffectPointer();
        if (m_compositorOwnsCursor) {
          setXcursor(m_compositorCursorName.c_str());
          refreshPointerFocus();
        } else {
          restoreClientCursor();
        }
      }
      return;
    }
    if (m_hideTimer == nullptr) {
      m_hideTimer = wl_event_loop_add_timer(wl_display_get_event_loop(m_server->display()), onHideTimer, this);
      if (m_hideTimer == nullptr) {
        return;
      }
    }
    if (!m_cursorHidden) {
      wl_event_source_timer_update(m_hideTimer, timeoutMs);
    }
  }

  void Cursor::hideCursor() {
    // Detaching the cursor surface in the middle of an implicit pointer grab
    // disrupts simultaneous mouse and keyboard input in games and other
    // interactive clients. The release restarts the inactivity timer, and a
    // later keypress can hide the cursor normally.
    if (m_cursorHidden || m_server->seat()->wlr()->pointer_state.button_count != 0) {
      return;
    }
    m_cursorHidden = true;
    m_server->focus().notePointerHover(nullptr);
    forwardEffectPointer();
    wlr_cursor_set_surface(m_cursor, nullptr, 0, 0);
    // An invisible cursor must not keep a client looking pointed at: drop pointer focus so the surface under it
    // receives leave and stops drawing hover state. A pointer constraint (a game's lock or confinement) owns that
    // focus instead: clearing it would strand the lock and churn leave/enter on every hide, so setPointerFocus keeps
    // focus on the constrained surface while hidden.
    if (m_activeConstraint == nullptr) {
      clearPointerFocus();
    }
  }

  void Cursor::forwardEffectPointer() const {
    for (const auto& output : m_server->outputs().all()) {
      output->zoom().pointerMoved(m_cursor->x, m_cursor->y);
    }
    if (m_server->effects().cursorEffectActive()) {
      m_server->effects().pointerMoved(m_cursor->x, m_cursor->y, !m_cursorHidden);
    }
  }

  void Cursor::handleOutputLayoutChange() {
    m_lockedMotion = {};
    if (!m_placedOnOutput && !wl_list_empty(&m_server->outputs().layout()->outputs)) {
      // Start on the first output's center rather than the layout origin corner.
      m_placedOnOutput = true;
      const wlr_output_layout_output* first = nullptr;
      first = wl_container_of(m_server->outputs().layout()->outputs.next, first, link);
      wlr_box box{};
      wlr_output_layout_get_box(m_server->outputs().layout(), first->output, &box);
      wlr_cursor_warp(m_cursor, nullptr, box.x + box.width / 2.0, box.y + box.height / 2.0);
    }
    m_server->effects().forgetPointerOutput();
    forwardEffectPointer();
  }

  int Cursor::onHideTimer(void* data) {
    static_cast<Cursor*>(data)->hideCursor();
    return 0;
  }

  bool Cursor::inputBlocksHotZones() const {
    // The open overview owns the pointer regardless of exclusive-keyboard layers (a shell may keep a keyboard capture
    // over it), so those layers do not block hot zones there. A closing overview follows the desktop rule.
    const bool overviewOpen = m_server->overview() != nullptr && m_server->overview()->interactive();
    const wlr_seat* seat = m_server->seat()->wlr();
    return !isPassthrough()
        || m_server->lock().active()
        || (!overviewOpen && m_server->focus().exclusiveKeyboardLayer() != nullptr)
        || seat->drag != nullptr
        || seat->pointer_state.button_count != 0;
  }

  const Keybind* Cursor::hotCornerAction(size_t* cornerIndex) const {
    const Config::HotCorners& configured = config().hotCorners;
    if (inputBlocksHotZones()) {
      return nullptr;
    }

    wlr_output* output = wlr_output_layout_output_at(m_server->outputs().layout(), m_cursor->x, m_cursor->y);
    wlr_box box{};
    if (output == nullptr) {
      return nullptr;
    }
    wlr_output_layout_get_box(m_server->outputs().layout(), output, &box);

    // A small logical area lets delayed corners remain reachable beside another output.
    const double horizontalExtent = std::min(kHotCornerExtent, box.width / 2.0);
    const double verticalExtent = std::min(kHotCornerExtent, box.height / 2.0);
    const bool left = m_cursor->x < box.x + horizontalExtent;
    const bool right = m_cursor->x >= box.x + box.width - horizontalExtent;
    const bool top = m_cursor->y < box.y + verticalExtent;
    const bool bottom = m_cursor->y >= box.y + box.height - verticalExtent;
    size_t index = configured.corners.size();
    if (left && top) {
      index = 0;
    } else if (right && top) {
      index = 1;
    } else if (left && bottom) {
      index = 2;
    } else if (right && bottom) {
      index = 3;
    }
    if (index == configured.corners.size()) {
      return nullptr;
    }
    const Config::HotCorner& corner = configured.corners[index];
    if (!corner.enabled || !corner.action) {
      return nullptr;
    }
    if (fullscreenBlocksHotZone(m_server->outputs().fromWlr(output))) {
      return nullptr;
    }
    if (cornerIndex != nullptr) {
      *cornerIndex = index;
    }
    return &*corner.action;
  }

  bool Cursor::fullscreenBlocksHotZone(const Output* umbrielOutput) const {
    const wlr_seat* seat = m_server->seat()->wlr();
    View* focused = View::fromSurface(seat->keyboard_state.focused_surface);
    // Zone handling precedes pointer-output refocus. Use the destination's remembered focus when the seat is
    // elsewhere, including click-to-focus sessions where crossing outputs does not move keyboard focus at all.
    if (umbrielOutput != nullptr && (focused == nullptr || focused->currentOutput() != umbrielOutput)) {
      const WorkspaceGroup* group = umbrielOutput->workspaceGroup();
      const Workspace* workspace = group != nullptr ? group->active() : nullptr;
      focused = workspace != nullptr ? workspace->focusedView() : nullptr;
    }
    return focused != nullptr
        && focused->mapped()
        && focused->onActiveWorkspace()
        && focused->currentOutput() == umbrielOutput
        && (focused->layoutFullscreen() || focused->currentFullscreen());
  }

  void Cursor::updateHotEdge(double dx, double dy, double oldX, double oldY) {
    const double overX = oldX + dx - m_cursor->x;
    const double overY = oldY + dy - m_cursor->y;
    m_hotEdge.release(dx, dy, overX, overY);
    const auto side = hotEdgeSide(dx, dy, overX, overY);
    if (!side) {
      return;
    }
    const Config::HotEdge& edge = config().hotEdges.edges[static_cast<size_t>(*side)];
    wlr_output_layout* layout = m_server->outputs().layout();
    wlr_output* output = wlr_output_layout_output_at(layout, m_cursor->x, m_cursor->y);
    if (output == nullptr
        || output != wlr_output_layout_output_at(layout, oldX, oldY)
        || inputBlocksHotZones()
        || wlr_seat_pointer_has_grab(m_server->seat()->wlr())
        || fullscreenBlocksHotZone(m_server->outputs().fromWlr(output))) {
      m_hotEdge.reset();
      return;
    }
    const bool overviewOpen = m_server->overview() != nullptr && m_server->overview()->interactive();
    if (!edge.enabled || !edge.action || (overviewOpen && !edge.overview)) {
      m_hotEdge.reset(*side);
      return;
    }

    std::vector<OutputBox> boxes;
    size_t referenceIndex = 0;
    for (const auto& candidate : m_server->outputs().all()) {
      wlr_box box{};
      wlr_output_layout_get_box(layout, candidate->wlr(), &box);
      if (box.width <= 0 || box.height <= 0) {
        continue;
      }
      if (candidate->wlr() == output) {
        referenceIndex = boxes.size();
      }
      boxes.push_back({box.x, box.y, box.width, box.height});
    }
    if (adjacentOutputIndex(boxes, referenceIndex, *side, m_cursor->x, m_cursor->y)) {
      m_hotEdge.reset(*side);
      return;
    }

    const bool horizontal = *side == OutputDirection::Left || *side == OutputDirection::Right;
    if (m_hotEdge.push(*side, std::abs(horizontal ? overX : overY), edge.resistancePx)) {
      Keybind triggered = *edge.action;
      m_server->bindings().execute(triggered);
    }
  }

  void Cursor::cancelHotCorner() {
    m_hotCornerPending = false;
    m_hotCornerTriggered = false;
    m_hotCornerIndex = config().hotCorners.corners.size();
    if (m_hotCornerTimer != nullptr) {
      wl_event_source_timer_update(m_hotCornerTimer, 0);
    }
  }

  void Cursor::updateHotCorner() {
    size_t cornerIndex = 0;
    const Keybind* action = hotCornerAction(&cornerIndex);
    if (action == nullptr) {
      cancelHotCorner();
      return;
    }
    if (cornerIndex != m_hotCornerIndex) {
      cancelHotCorner();
      m_hotCornerIndex = cornerIndex;
    }
    updatePointerOutput();
    if (m_hotCornerTriggered) {
      return;
    }
    const int delayMs = config().hotCorners.corners[cornerIndex].delayMs;
    if (delayMs == 0) {
      m_hotCornerTriggered = true;
      Keybind triggered = *action;
      m_server->bindings().execute(triggered);
      return;
    }
    if (m_hotCornerPending) {
      return;
    }
    if (m_hotCornerTimer == nullptr) {
      m_hotCornerTimer =
          wl_event_loop_add_timer(wl_display_get_event_loop(m_server->display()), onHotCornerTimer, this);
      if (m_hotCornerTimer == nullptr) {
        return;
      }
    }
    m_hotCornerPending = true;
    wl_event_source_timer_update(m_hotCornerTimer, delayMs);
  }

  int Cursor::onHotCornerTimer(void* data) {
    auto* cursor = static_cast<Cursor*>(data);
    cursor->m_hotCornerPending = false;
    size_t cornerIndex = 0;
    if (const Keybind* action = cursor->hotCornerAction(&cornerIndex);
        action != nullptr && cornerIndex == cursor->m_hotCornerIndex) {
      cursor->m_hotCornerTriggered = true;
      Keybind triggered = *action;
      cursor->m_server->bindings().execute(triggered);
    }
    return 0;
  }

  bool Cursor::tiledMoveDragActive() const {
    const auto* grab = std::get_if<MoveGrab>(&m_grab);
    return grab != nullptr && grab->view != nullptr && !grab->pending && grab->target == DragTarget::Tiled;
  }

  Cursor::EdgeScrollTargets Cursor::edgeScrollTargets() const {
    EdgeScrollTargets targets;
    const Config::Input::DragEdgeScroll& edge = config().input.dragEdgeScroll;
    Overview* overview = m_server->overview();
    const bool overviewActive = overview != nullptr && overview->active();
    // An overview card drag is a first-class drag here: it may slide the strip AND the workspace filmstrip. Data
    // drags AND compositor tiled moves keep the overview exclusion (DnD-overview semantics, pinned by
    // drag/data_drag_edge_scroll.sh; the MoveGrab-in-overview drag model belongs to a later wave). A concurrent
    // pointer-scroll button press owns the motion while it runs, so the card's frozen drop row must not pair
    // with the live pointer's edge ramp; the machinery stands down until the hold is the card's alone. A card
    // drag measures from the output's edges, the other drags from the usable area's.
    const bool cardDrag = overview != nullptr && overview->cardDragging() && !overview->pointerScrollPressed();
    const bool tiledMove = tiledMoveDragActive();
    if (!edge.enabled
        || m_server->lock().active()
        || (m_server->seat()->wlr()->drag == nullptr && !tiledMove && !cardDrag)
        || (overviewActive && !cardDrag)) {
      return targets;
    }

    wlr_output* wlrOutput = wlr_output_layout_output_at(m_server->outputs().layout(), m_cursor->x, m_cursor->y);
    Output* output = m_server->outputs().fromWlr(wlrOutput);
    WorkspaceGroup* group = output != nullptr ? output->workspaceGroup() : nullptr;
    Workspace* active = group != nullptr ? group->active() : nullptr;
    if (output == nullptr || active == nullptr) {
      return targets;
    }

    Workspace* workspace = cardDrag ? overview->dragScrollWorkspace(*output) : active;

    wlr_box area{};
    if (cardDrag) {
      wlr_output_layout_get_box(m_server->outputs().layout(), wlrOutput, &area);
    } else {
      area = active->usableArea();
    }
    const auto edgeSpeed = [&](bool verticalAxis, double* speed) {
      *speed = 0;
      if (cardDrag && overview->dragAxisOwner(verticalAxis) != DragScrollOwner::Idle) {
        return false;
      }
      const double origin = verticalAxis ? area.y : area.x;
      const double extent = verticalAxis ? area.height : area.width;
      if (extent <= 0) {
        return false;
      }
      const double trigger = std::min(static_cast<double>(edge.triggerZone), extent / 2.0);
      const double position = verticalAxis ? m_cursor->y : m_cursor->x;
      if (cardDrag) {
        *speed = DragNavigation::edgeVelocity(position, origin, extent, trigger, edge.maxSpeed);
      } else if (position < origin + trigger) {
        *speed = -edge.maxSpeed * std::clamp((origin + trigger - position) / trigger, 0.0, 1.0);
      } else if (position > origin + extent - trigger) {
        *speed = edge.maxSpeed * std::clamp((position - (origin + extent - trigger)) / trigger, 0.0, 1.0);
      }
      return *speed != 0;
    };

    ScrollingLayout* scrolling = workspace != nullptr ? workspace->scrollingLayout() : nullptr;
    if (scrolling != nullptr && !scrolling->columns().empty()) {
      const bool vertical = workspace->scrollingVertical();
      double speed = 0;
      if (edgeSpeed(vertical, &speed)) {
        const double oldScroll = scrolling->scroll();
        const auto maximum = static_cast<double>(scrolling->maxScroll(workspace->scrollViewportExtent()));
        const bool atScrollLimit = (speed < 0 && oldScroll <= 0) || (speed > 0 && oldScroll >= maximum);
        if (maximum > 0 && !atScrollLimit) {
          targets.workspace = workspace;
          targets.workspaceSpeed = speed;
        }
      }
    }

    if (cardDrag) {
      const bool verticalAxis = group->workspaceAxis() == WorkspaceAxis::Vertical;
      double speed = 0;
      if (edgeSpeed(verticalAxis, &speed) && overview->filmstripEdgeScrolling(*output, speed)) {
        targets.filmstrip = output;
        targets.filmstripSpeed = speed;
      }
    }
    return targets;
  }

  void Cursor::updateDataDragEdgeScroll() {
    const Config::Input::DragEdgeScroll& edge = config().input.dragEdgeScroll;
    const EdgeScrollTargets targets = edgeScrollTargets();
    if (targets.workspace == nullptr && targets.filmstrip == nullptr) {
      cancelDataDragEdgeScroll();
      return;
    }
    const uint32_t now = monotonicMsec();
    if (targets.workspace != m_dataDragEdgeScrollWorkspace
        || std::signbit(targets.workspaceSpeed) != std::signbit(m_dataDragEdgeScrollSpeed)) {
      settleDataDragEdgeScrollStrip();
      m_stripClock = {.since = now};
    }
    if (targets.filmstrip != m_dataDragEdgeScrollFilmstrip
        || std::signbit(targets.filmstripSpeed) != std::signbit(m_dataDragEdgeScrollFilmstripSpeed)) {
      m_rowClock = {.since = now};
    }
    m_dataDragEdgeScrollWorkspace = targets.workspace;
    m_dataDragEdgeScrollFilmstrip = targets.filmstrip;
    m_dataDragEdgeScrollSpeed = targets.workspaceSpeed;
    m_dataDragEdgeScrollFilmstripSpeed = targets.filmstripSpeed;
    if (m_edgeTimerArmed) {
      return;
    }
    if (m_dataDragEdgeScrollTimer == nullptr) {
      m_dataDragEdgeScrollTimer =
          wl_event_loop_add_timer(wl_display_get_event_loop(m_server->display()), onDataDragEdgeScrollTimer, this);
      if (m_dataDragEdgeScrollTimer == nullptr) {
        return;
      }
    }
    m_edgeTimerArmed = true;
    wl_event_source_timer_update(
        m_dataDragEdgeScrollTimer, edge.delayMs > 0 ? edge.delayMs : kDataDragEdgeScrollTickMs
    );
  }

  void Cursor::cancelDataDragEdgeScroll() {
    if (m_dataDragEdgeScrollTimer != nullptr) {
      wl_event_source_timer_update(m_dataDragEdgeScrollTimer, 0);
    }
    settleDataDragEdgeScrollStrip();
    m_dataDragEdgeScrollFilmstrip = nullptr;
    m_dataDragEdgeScrollSpeed = 0;
    m_dataDragEdgeScrollFilmstripSpeed = 0;
    m_edgeTimerArmed = false;
  }

  void Cursor::settleDataDragEdgeScrollStrip() {
    if (Workspace* workspace = m_dataDragEdgeScrollWorkspace) {
      m_dataDragEdgeScrollWorkspace = nullptr;
      if (ScrollingLayout* scrolling = workspace->scrollingLayout();
          scrolling != nullptr && scrolling->settleScroll()) {
        workspace->markArrange(false);
      }
    }
  }

  void Cursor::forgetDataDragEdgeScrollWorkspace(const Workspace* workspace) {
    if (m_dataDragEdgeScrollWorkspace == workspace) {
      m_dataDragEdgeScrollWorkspace = nullptr;
    }
  }

  int Cursor::onDataDragEdgeScrollTimer(void* data) {
    return static_cast<Cursor*>(data)->handleDataDragEdgeScrollTimer();
  }

  uint32_t Cursor::EdgeClock::advance(uint32_t now, uint32_t delay) {
    const uint32_t age = now - since;
    if (!moving && age < delay) {
      return 0;
    }
    const uint32_t elapsed = moving ? age : age - delay;
    moving = true;
    since = now;
    return std::min(elapsed, kDataDragEdgeScrollMaxElapsedMs);
  }

  int Cursor::handleDataDragEdgeScrollTimer() {
    updateDataDragEdgeScroll();
    if (!m_edgeTimerArmed) {
      return 0;
    }
    const uint32_t now = monotonicMsec();
    const auto delay = static_cast<uint32_t>(config().input.dragEdgeScroll.delayMs);
    if (m_dataDragEdgeScrollWorkspace != nullptr) {
      const uint32_t elapsed = m_stripClock.advance(now, delay);
      if (elapsed > 0) {
        ScrollingLayout* scrolling = m_dataDragEdgeScrollWorkspace->scrollingLayout();
        const auto maximum = scrolling != nullptr
            ? static_cast<double>(scrolling->maxScroll(m_dataDragEdgeScrollWorkspace->scrollViewportExtent()))
            : 0.0;
        const double oldScroll = scrolling != nullptr ? scrolling->scroll() : 0.0;
        const double nextScroll = scrolling != nullptr
            ? std::clamp(oldScroll + m_dataDragEdgeScrollSpeed * static_cast<double>(elapsed) / 1000.0, 0.0, maximum)
            : oldScroll;
        if (nextScroll == oldScroll) {
          // Nothing left to move: sink the strip and let the filmstrip (if any) carry the machine, else stop.
          settleDataDragEdgeScrollStrip();
          m_dataDragEdgeScrollSpeed = 0;
        } else {
          if (Overview* overview = m_server->overview(); overview != nullptr && overview->cardDragging()) {
            overview->panDragStrip(*m_dataDragEdgeScrollWorkspace, nextScroll, true);
          } else {
            scrolling->setInteractiveScroll(nextScroll);
            m_dataDragEdgeScrollWorkspace->markArrange(false);
          }
        }
      }
    }
    if (m_dataDragEdgeScrollFilmstrip != nullptr) {
      const uint32_t elapsed = m_rowClock.advance(now, delay);
      if (elapsed > 0) {
        m_server->overview()->advanceFilmstripEdgeScroll(
            *m_dataDragEdgeScrollFilmstrip, m_dataDragEdgeScrollFilmstripSpeed, elapsed
        );
      }
    }
    if (m_edgeTimerArmed) {
      wl_event_source_timer_update(m_dataDragEdgeScrollTimer, kDataDragEdgeScrollTickMs);
    }
    return 0;
  }

  void Cursor::warpToPreservingFocus(double lx, double ly) { warpTo(lx, ly, false); }

  wlr_box Cursor::viewTargetBox(View& view) {
    Output* output = view.currentOutput();
    if (output == nullptr) {
      return {};
    }
    wlr_box outputBox{};
    wlr_output_layout_get_box(m_server->outputs().layout(), output->wlr(), &outputBox);
    if (outputBox.width <= 0 || outputBox.height <= 0) {
      return {};
    }

    wlr_box target = view.presentedBox();
    Workspace* workspace = view.workspace();
    if (view.layoutFullscreen()) {
      target = outputBox;
    } else if (view.maximizedToEdges()) {
      target = output->usableArea();
    } else if (view.tiled() && workspace != nullptr) {
      // A focus or move may have updated the scrolling offset and marked the layout stale. Flush it before reading the
      // final logical target, while leaving its visual transition animated.
      workspace->flushArrange();
      target = workspace->layout().targetBox(&view);
    } else {
      target.x = view.layoutTargetX();
      target.y = view.layoutTargetY();
    }
    if (target.width <= 0 || target.height <= 0) {
      target = outputBox;
    }
    return target;
  }

  namespace {
    // The part of `target` on the view's output, where the cursor can land; the whole output when none of it is.
    wlr_box visibleWarpBox(wlr_output_layout* layout, View& view, const wlr_box& target) {
      wlr_box outputBox{};
      if (const Output* output = view.currentOutput(); output != nullptr) {
        wlr_output_layout_get_box(layout, output->wlr(), &outputBox);
      }
      wlr_box visible{};
      if (!wlr_box_intersection(&visible, &target, &outputBox)) {
        return outputBox;
      }
      return visible;
    }
  } // namespace

  bool Cursor::warpToView(View& view) {
    const wlr_box target = viewTargetBox(view);
    if (wlr_box_empty(&target)) {
      return false;
    }
    const wlr_box visible = visibleWarpBox(m_server->outputs().layout(), view, target);
    warpToPreservingFocus(visible.x + visible.width / 2.0, visible.y + visible.height / 2.0);
    return true;
  }

  void Cursor::warpTo(double lx, double ly, bool allowFocusChange) {
    // A compositor warp is not pointer activity: a cursor hidden by typing or inactivity stays hidden at its new
    // position until the user touches a pointing device.
    if (!m_cursorHidden) {
      noteActivity();
    }
    const double oldX = m_cursor->x;
    const double oldY = m_cursor->y;
    wlr_cursor_warp(m_cursor, nullptr, lx, ly);
    processMotion(monotonicMsec(), oldX, oldY, allowFocusChange);
    if (!allowFocusChange) {
      // The cursor was carried to a window rather than moved onto it, so the window it lands on counts as already seen.
      wlr_surface* surface = nullptr;
      double sx = 0;
      double sy = 0;
      LayerSurface* layer = nullptr;
      View* view = m_server->focus().viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);
      if (layer == nullptr && view != nullptr) {
        m_hoverView = view;
      }
    }
  }

  void Cursor::resetMode() {
    clearDropZonePreview();
    hideMoveHint();
    cancelDataDragEdgeScroll();
    View* view = grabbedView();
    if (std::holds_alternative<ScrollDragGrab>(m_grab)) {
      m_server->gestures()->endPointerScroll(true, 0);
    }
    const bool restoreDragPresentation = isDraggingView(view);
    std::optional<MoveGrab> move;
    if (auto* grab = std::get_if<MoveGrab>(&m_grab); grab != nullptr && grab->view != nullptr) {
      if (grab->physics) {
        grab->view->endDragPhysics();
      }
      move = std::move(*grab);
    }
    const auto* tiledResize = std::get_if<TiledResizeGrab>(&m_grab);
    Workspace* resizedWorkspace = tiledResize != nullptr ? tiledResize->workspace : nullptr;
    const auto* floatingResize = std::get_if<FloatingResizeGrab>(&m_grab);
    const bool restoreResizePresentation = floatingResize != nullptr;
    if (floatingResize != nullptr && floatingResize->view != nullptr) {
      floatingResize->view->finishFloatingResize();
      floatingResize->view->endResizePhysics();
    }
    m_toplevelDrag = false;
    m_grab = PassthroughGrab{};
    m_grabButton = 0;
    if (restoreDragPresentation && view != nullptr) {
      view->restoreHomePresentation();
      // A drag abandoned outside its drop path (session lock mid-drag, the
      // toplevel-drag detach endings) never runs finishFloatMove. Settle here
      // exactly like a drop: nothing else re-clamps where the drag parked the
      // window, and the margin must hold without waiting for a usable change.
      if (view->floating()) {
        view->settleFloatingDrop(view->layoutX(), view->layoutY());
      }
    }
    if (move.has_value()) {
      Workspace* workspace = view->workspace();
      // Puts back a tile the drag left out of the layout by ending without a drop, as when the overview cancels it.
      if (view->mapped()
          && view->tiled()
          && move->tabGroup.tabs.empty()
          && move->sourceColumn >= 0
          && workspace == move->sourceWorkspace
          && workspace->layout().columnOf(view) < 0) {
        returnTile(*workspace, *view, move->sourceColumn, move->sourceRow, move->sourceWidth, move->sourceHeights);
        workspace->markArrange(true);
      }
      if (!move->tabGroup.tabs.empty()) {
        landTabGroup(*view, move->tabGroup, /*closing=*/!view->mapped());
      }
      if (view->mapped() && workspace != nullptr) {
        restoreColumnHeights(*workspace, *view, move->sourceHeights, /*animate=*/true);
      }
    }
    if (view != nullptr) {
      view->closeReleaseRehomeWindow();
    }
    // Resize scaling belongs to the grab, including every sibling tile it resizes. Clear it before restoring clips:
    // an unchanged clip otherwise keeps the scaled source/destination until the client commits again.
    if (resizedWorkspace != nullptr) {
      for (View* resized : resizedWorkspace->allViews()) {
        if (resized->mapped() && resized->tiled()) {
          resized->resetPresentedSurface();
          resized->syncOwnedPresentation();
        }
      }
    } else if (restoreResizePresentation && view != nullptr && view->mapped()) {
      view->resetPresentedSurface();
      view->adoptFloatingClientSize();
      view->syncOwnedPresentation();
    }
    refreshInteractiveCursor();
  }

  void Cursor::cancelStaleTiledResize() {
    if (const auto* pending = std::get_if<PendingResizeGrab>(&m_grab); pending != nullptr) {
      // The deferred press carries press-time edges; a layout swap since then
      // makes them mean something else.
      if (pending->view == nullptr
          || (pending->layout != nullptr
              && (pending->view->workspace() != pending->workspace
                  || &pending->workspace->layout() != pending->layout))) {
        resetMode();
      }
      return;
    }
    const auto* grab = std::get_if<TiledResizeGrab>(&m_grab);
    if (grab != nullptr
        && (grab->workspace == nullptr
            || grab->session == nullptr
            || grab->session->ownerLayout() != &grab->workspace->layout())) {
      resetMode();
    }
  }

  void Cursor::cancelLayoutInteraction() {
    // An axis change keeps the same layout object, so cancelStaleTiledResize()
    // cannot see it; the session's edges would still mean the old orientation.
    // A deferred resize press stores the same kind of press-time edges.
    if (std::holds_alternative<ScrollDragGrab>(m_grab)
        || std::holds_alternative<TiledResizeGrab>(m_grab)
        || std::holds_alternative<PendingResizeGrab>(m_grab)) {
      resetMode();
    }
  }

  void Cursor::onSceneUpdate(wl_listener* listener, void* /*data*/) {
    Cursor* self;
    self = wl_container_of(listener, self, m_sceneUpdate);
    ++self->m_sceneUpdates;
  }

  void Cursor::onSceneInput(wl_listener* listener, void* /*data*/) {
    Cursor* self;
    self = wl_container_of(listener, self, m_sceneInput);
    ++self->m_sceneUpdates;
  }

  void Cursor::rememberPointerHit(PointerHit hit) {
    hit.sceneUpdates = m_sceneUpdates;
    // A lock hides every window from the pointer without necessarily touching the scene first.
    hit.valid = m_sceneUpdate.link.next != nullptr && m_sceneInput.link.next != nullptr && !m_server->lock().active();
    m_pointerHit = hit;
  }

  const Cursor::PointerHit* Cursor::currentPointerHit(const PointerHit& hit, double x, double y) const {
    if (!hit.valid || hit.x != x || hit.y != y || hit.sceneUpdates != m_sceneUpdates || m_server->lock().active()) {
      return nullptr;
    }
    return &hit;
  }

  void Cursor::onMotion(wl_listener* listener, void* data) {
    Cursor* self;
    self = wl_container_of(listener, self, m_motion);
    self->handleMotion(data);
  }

  void Cursor::onMotionAbsolute(wl_listener* listener, void* data) {
    Cursor* self;
    self = wl_container_of(listener, self, m_motionAbsolute);
    self->handleMotionAbsolute(data);
  }

  void Cursor::onButton(wl_listener* listener, void* data) {
    Cursor* self;
    self = wl_container_of(listener, self, m_button);
    self->handleButton(data);
  }

  void Cursor::onAxis(wl_listener* listener, void* data) {
    Cursor* self;
    self = wl_container_of(listener, self, m_axis);
    self->handleAxis(data);
  }

  void Cursor::onFrame(wl_listener* listener, void* /*data*/) {
    Cursor* self;
    self = wl_container_of(listener, self, m_frame);
    self->handleFrame();
  }

  void Cursor::sendRelativeMotion(uint32_t timeMsec, double dx, double dy, double unaccelDx, double unaccelDy) {
    const uint64_t timeUsec = static_cast<uint64_t>(timeMsec) * 1000;
    wlr_relative_pointer_manager_v1_send_relative_motion(
        m_server->relativePointerManager(), m_server->seat()->wlr(), timeUsec, dx, dy, unaccelDx, unaccelDy
    );
  }

  void Cursor::handleMotion(void* data) {
    auto* event = static_cast<wlr_pointer_motion_event*>(data);
    noteActivity();
    m_server->notifyInputActivity();

    if (m_server->screenshots().selecting()) {
      wlr_cursor_move(m_cursor, &event->pointer->base, event->delta_x, event->delta_y);
      setCompositorCursor(m_server->screenshots().motion());
      return;
    }

    // Ahead of relative-pointer broadcasts, pointer constraints, and output clamping, so a barrier crossing sees the
    // unclipped motion and its overshoot.
    if (InputCapture* capture = m_server->inputCapture(); capture != nullptr) {
      if (m_server->physicalInputDevice(&event->pointer->base)) {
        if (capture->captureMotion(
                event->time_msec, m_cursor->x, m_cursor->y, event->delta_x, event->delta_y, canCaptureInput()
            )) {
          return;
        }
      } else if ((capture->capabilities() & 2U) != 0) {
        return;
      }
    }

    sendRelativeMotion(event->time_msec, event->delta_x, event->delta_y, event->unaccel_dx, event->unaccel_dy);

    if (refreshPointerLock()) {
      m_hotEdge.reset();
      rememberHintBeforeRelativeMotion();
      return;
    }

    double dx = event->delta_x;
    double dy = event->delta_y;
    if (m_activeConstraint != nullptr
        && m_activeConstraint->type == WLR_POINTER_CONSTRAINT_V1_CONFINED
        && !confineDelta(&dx, &dy)) {
      m_hotEdge.reset();
      return;
    }

    const double requestedDx = dx;
    const double requestedDy = dy;
    confineRuleDelta(&dx, &dy);
    promotePendingResize(m_cursor->x + dx, m_cursor->y + dy);
    const double oldX = m_cursor->x;
    const double oldY = m_cursor->y;
    wlr_cursor_move(m_cursor, &event->pointer->base, dx, dy);
    if (m_activeConstraint == nullptr && dx == requestedDx && dy == requestedDy) {
      updateHotEdge(dx, dy, oldX, oldY);
    } else {
      m_hotEdge.reset();
    }
    processMotion(event->time_msec, oldX, oldY);
  }

  void Cursor::handleMotionAbsolute(void* data) {
    auto* event = static_cast<wlr_pointer_motion_absolute_event*>(data);
    noteActivity();
    m_server->notifyInputActivity();
    m_hotEdge.reset();
    double lx = 0;
    double ly = 0;
    wlr_cursor_absolute_to_layout_coords(m_cursor, &event->pointer->base, event->x, event->y, &lx, &ly);
    if (m_server->screenshots().selecting()) {
      if (m_lockedMotion.selectionOrigin) {
        // Resume relative input from the device's last sample, without replaying the selection drag.
        m_lockedMotion.positions[&event->pointer->base] = {lx, ly};
        m_lockedMotion.hintBeforeRelative.reset();
      }
      wlr_cursor_warp_closest(m_cursor, &event->pointer->base, lx, ly);
      setCompositorCursor(m_server->screenshots().motion());
      return;
    }
    const bool locked = refreshPointerLock();

    if (InputCapture* capture = m_server->inputCapture(); capture != nullptr) {
      if (m_server->physicalInputDevice(&event->pointer->base)) {
        if (capture->captureAbsoluteMotion(
                event->time_msec, m_cursor->x, m_cursor->y, lx, ly, canCaptureInput(), &event->pointer->base
            )) {
          return;
        }
      } else if ((capture->capabilities() & 2U) != 0) {
        return;
      }
    }

    if (locked) {
      sendLockedAbsoluteMotion(&event->pointer->base, event->time_msec, lx, ly);
      return;
    }

    const double oldX = m_cursor->x;
    const double oldY = m_cursor->y;
    double dx = lx - m_cursor->x;
    double dy = ly - m_cursor->y;
    if (m_activeConstraint != nullptr
        && m_activeConstraint->type == WLR_POINTER_CONSTRAINT_V1_CONFINED
        && !confineDelta(&dx, &dy)) {
      return;
    }
    confineRuleDelta(&dx, &dy);
    promotePendingResize(m_cursor->x + dx, m_cursor->y + dy);
    wlr_cursor_move(m_cursor, &event->pointer->base, dx, dy);
    processMotion(event->time_msec, oldX, oldY);
  }

  void Cursor::handleButton(void* data) {
    auto* event = static_cast<wlr_pointer_button_event*>(data);
    if (InputCapture* capture = m_server->inputCapture(); capture != nullptr && (capture->capabilities() & 2U) != 0) {
      m_server->notifyIdleActivity();
      if (event->state == WL_POINTER_BUTTON_STATE_RELEASED) {
        m_server->bindings().pendingReleases().forgetPress(&event->pointer->base, event->button);
        std::erase(m_swallowedButtons, event->button);
      }
      if (m_server->physicalInputDevice(&event->pointer->base)) {
        capture->captureButton(event->time_msec, event->button, event->state == WL_POINTER_BUTTON_STATE_PRESSED);
      }
      return;
    }
    processButton(&event->pointer->base, event->time_msec, event->button, event->state);
  }

  bool Cursor::pointerBusy() const {
    const wlr_seat* seat = m_server->seat()->wlr();
    const auto* overview = m_server->overview();
    return !isPassthrough()
        || m_ssdButtonPress.view != nullptr
        || !m_switcherPresses.empty()
        || seat->pointer_state.button_count != 0
        || seat->drag != nullptr
        || (overview != nullptr && overview->hasPointerPress());
  }

  bool Cursor::canCaptureInput() const {
    const auto* seat = m_server->seat()->wlr();
    return !pointerBusy()
        && wl_list_empty(&seat->touch_state.touch_points)
        && !m_server->lock().active()
        && m_server->lock().session() == nullptr
        && (m_server->session() == nullptr || m_server->session()->active)
        && !m_server->overlays().modalVisible()
        && m_activeConstraint == nullptr
        && !m_server->gestures()->movingContent()
        && (m_server->overview() == nullptr || !m_server->overview()->active())
        && !wlr_seat_keyboard_has_grab(m_server->seat()->wlr());
  }

  Cursor::SelectionInput Cursor::selectionInput() const {
    auto* seat = m_server->seat()->wlr();
    const auto* capture = m_server->inputCapture();
    if ((capture && capture->active())
        || m_server->overlays().permissionVisible()
        || !wl_list_empty(&seat->touch_state.touch_points)) {
      return SelectionInput::Blocked;
    }
    if (seat->drag != nullptr) {
      return seat->drag->grab_type == WLR_DRAG_GRAB_KEYBOARD_POINTER ? SelectionInput::WaitForRelease
                                                                     : SelectionInput::Blocked;
    }
    if ((wlr_seat_pointer_has_grab(seat) || wlr_seat_keyboard_has_grab(seat)) && !m_server->hasPopupGrab()) {
      return SelectionInput::Blocked;
    }
    return pointerBusy() ? SelectionInput::WaitForRelease : SelectionInput::Ready;
  }

  void Cursor::beginSelection() {
    // The frozen frame is already captured. Settle the interrupted swipe before it loses its end event.
    m_server->gestures()->cancelActive();
    if (auto* overview = m_server->overview()) {
      overview->cancelNavigation();
    }
    cancelHotCorner();
    if (m_activeConstraint != nullptr) {
      // Keep client focus and even one-shot locks intact while the selector borrows the cursor.
      m_lockedMotion.selectionOrigin = PointerPosition{m_cursor->x, m_cursor->y};
    } else {
      clearPointerFocus();
    }
    updateRegionCursor();
  }

  void Cursor::updateRegionCursor() {
    if (m_server->screenshots().selecting()) {
      noteActivity();
      setCompositorCursor(m_server->screenshots().motion());
    } else {
      if (const auto origin = std::exchange(m_lockedMotion.selectionOrigin, std::nullopt)) {
        wlr_cursor_warp_closest(m_cursor, nullptr, origin->x, origin->y);
      }
      setCompositorCursor(nullptr);
      refreshPointerFocus();
      // Also picks up a constraint requested while the selection held the pointer focus.
      updateConstraintForSurface(m_server->seat()->wlr()->pointer_state.focused_surface);
    }
  }

  void Cursor::setInputCaptured(bool captured) {
    if (captured) {
      cancelHotCorner();
      clearPointerFocus();
      hideCursor();
    } else {
      noteActivity();
      refreshPointerFocus();
    }
  }

  void Cursor::handleAxis(void* data) {
    auto* event = static_cast<wlr_pointer_axis_event*>(data);
    if (m_server->screenshots().selecting()) {
      m_server->notifyInputActivity();
      if (event->orientation == WL_POINTER_AXIS_VERTICAL_SCROLL) {
        m_server->screenshots().axis(event->delta != 0 ? event->delta : event->delta_discrete / 8.0);
      }
      return;
    }
    if (InputCapture* capture = m_server->inputCapture(); capture != nullptr && (capture->capabilities() & 2U) != 0) {
      m_server->notifyIdleActivity();
      if (m_server->physicalInputDevice(&event->pointer->base)) {
        capture->captureAxis(event->time_msec, event->orientation, event->delta, event->delta_discrete);
      }
      return;
    }
    noteActivity();
    if (event->delta == 0 && event->delta_discrete == 0) {
      m_server->notifyIdleActivity();
    } else {
      m_server->notifyInputActivity();
    }
    m_server->bindings().cancelModifierTap();
    cancelHotCorner();

    const uint32_t modifiers = m_server->bindings().modifiers();
    const uint32_t effective = modifiers & ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2);

    // Determine this event's signed wheel direction from delta and orientation.
    const bool isVertical = event->orientation == WL_POINTER_AXIS_VERTICAL_SCROLL;
    if (Overview* overview = m_server->overview(); overview != nullptr
        && event->source == WL_POINTER_AXIS_SOURCE_FINGER
        && overview->consumeDragTail(event->pointer, isVertical, event->delta == 0)) {
      return;
    }
    const double rawDelta = event->delta_discrete != 0 ? static_cast<double>(event->delta_discrete) : event->delta;
    WheelDirection eventDir;
    if (isVertical) {
      eventDir = rawDelta < 0 ? WheelDirection::Up : WheelDirection::Down;
    } else {
      eventDir = rawDelta < 0 ? WheelDirection::Left : WheelDirection::Right;
    }

    const bool shiftWheel = effective == WLR_MODIFIER_SHIFT && event->source != WL_POINTER_AXIS_SOURCE_FINGER;
    const bool boundShiftWheel = shiftWheel && std::ranges::any_of(config().keybinds, [&](const Keybind& bind) {
                                   return bind.submap == m_server->bindings().activeSubmap()
                                       && bind.wheel == eventDir
                                       && effective == (bind.modifiers | (bind.useMod ? m_server->modKey() : 0));
                                 });
    // Shift maps vertical wheel travel onto the horizontal axis. The switcher owns scrolling even with Alt held.
    if (Overview* overview = m_server->overview(); overview != nullptr
        && overview->active()
        && (overview->switching() || effective == 0 || (shiftWheel && !boundShiftWheel))) {
      double sx = 0;
      double sy = 0;
      wlr_surface* surface = nullptr;
      LayerSurface* layer = nullptr;
      m_server->focus().viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);
      if (overview->switching() || !overviewPassthroughLayer(layer)) {
        if (!overview->interactive()) {
          return;
        }
        if (event->source == WL_POINTER_AXIS_SOURCE_FINGER) {
          resetWheelAccumulation();
          // libinput already applies natural scrolling to axis events.
          overview->handleTouchpadAxis(
              event->pointer, isVertical, event->delta, event->time_msec, m_cursor->x, m_cursor->y
          );
          return;
        }
        const bool overviewVertical = isVertical && !shiftWheel;
        const int axis = overviewVertical ? 0 : 1;
        const double factor =
            overviewVertical ? config().overview.scrollFactorVertical : config().overview.scrollFactorHorizontal;
        m_wheelAccum[axis] +=
            (event->delta_discrete != 0 ? static_cast<double>(event->delta_discrete) / 120.0 : event->delta / 15.0)
            * factor;
        double& accumulated = m_wheelAccum[axis];
        while (std::abs(accumulated) >= 1.0) {
          overview->handleAxisNotch(overviewVertical, accumulated, m_cursor->x, m_cursor->y);
          accumulated -= std::copysign(1.0, accumulated);
        }
        return;
      }
    }

    // The axis is not going to the filmstrip: a modifier chord, a panel underneath, or no overview at all. Whatever
    // gesture was in flight has lost its input stream.
    if (Overview* overview = m_server->overview()) {
      overview->cancelNavigation();
    }
    // Arm only when a bind matches this exact direction and modifier set.
    bool armed = false;
    for (const Keybind& bind : config().keybinds) {
      if (bind.wheel != eventDir) {
        continue;
      }
      const uint32_t expected = bind.modifiers | (bind.useMod ? m_server->modKey() : 0);
      if (effective == expected) {
        armed = true;
        break;
      }
    }

    const int orientation = isVertical ? 0 : 1;
    if (isVertical) {
      if (!armed && effective == 0 && scrollTitleBar(event, eventDir == WheelDirection::Up)) {
        return;
      }
      // Horizontal events keep the partial notch: a touchpad interleaves both axes.
      m_titleBarWheelView = nullptr;
    }
    // An unmodified wheel over a tab bar steps through its tabs.
    if (!armed && effective == 0 && scrollTabBar(event, orientation)) {
      return;
    }
    if (!armed) {
      m_wheelAccum[orientation] = 0;
      wlr_surface* focused = m_server->seat()->wlr()->pointer_state.focused_surface;
      View* view = focused != nullptr ? View::fromSurface(wlr_surface_get_root_surface(focused)) : nullptr;
      const double scale = appScrollFactor(event->pointer, isVertical, view);
      // Touchpads send no value120, so this only scales wheel notches; wlroots accumulates partial ones.
      wlr_seat_pointer_notify_axis(
          m_server->seat()->wlr(), event->time_msec, event->orientation, event->delta * scale,
          static_cast<int32_t>(std::lround(event->delta_discrete * scale)), event->source, event->relative_direction
      );
      return;
    }

    // Accumulate normalized notches.
    const double notches =
        event->delta_discrete != 0 ? static_cast<double>(event->delta_discrete) / 120.0 : event->delta / 15.0;
    m_wheelAccum[orientation] += notches;

    double& acc = m_wheelAccum[orientation];
    while (std::abs(acc) >= 1.0) {
      WheelDirection direction;
      if (isVertical) {
        direction = acc < 0 ? WheelDirection::Up : WheelDirection::Down;
      } else {
        direction = acc < 0 ? WheelDirection::Left : WheelDirection::Right;
      }
      if (m_server->bindings().handleWheel(direction, modifiers)) {
        // A wheel action can move the strip without pointer motion. Recompute
        // the active target so release drops where the pointer now points.
        updateDropTarget();
      }
      acc -= std::copysign(1.0, acc);
    }
  }

  bool Cursor::scrollTabBar(const wlr_pointer_axis_event* event, int orientation) {
    double sx = 0;
    double sy = 0;
    wlr_surface* surface = nullptr;
    LayerSurface* layer = nullptr;
    View* view = m_server->focus().viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);
    const std::optional<TabHit> hit = tabBarHitAt(*m_server, m_cursor->x, m_cursor->y, surface, view, layer);
    Workspace* workspace = hit ? hit->tab->workspace() : nullptr;
    if (workspace == nullptr || !workspace->layoutConfig().tabs.scrollSwitchesTabs) {
      return false;
    }
    double& accumulated = m_wheelAccum[orientation];
    accumulated +=
        event->delta_discrete != 0 ? static_cast<double>(event->delta_discrete) / 120.0 : event->delta / 15.0;
    while (std::abs(accumulated) >= 1.0) {
      const int direction = accumulated < 0 ? -1 : 1;
      accumulated -= direction;
      if (View* target = workspace->tabs().stepFrom(hit->tab, direction)) {
        m_server->focus().focusView(target, FocusReason::PointerPress);
      }
    }
    return true;
  }

  View* Cursor::titleBarWheelTarget() const {
    wlr_seat* seat = m_server->seat()->wlr();
    if (!isPassthrough()
        || m_server->focus().exclusiveKeyboardLayer() != nullptr
        || (m_server->overview() != nullptr && m_server->overview()->active())
        || pointerFocusPinned()
        || seat->drag != nullptr
        || wlr_seat_pointer_has_grab(seat)) {
      return nullptr;
    }
    const auto hit = m_server->focus().ssdFrameAt(m_cursor->x, m_cursor->y);
    return hit && hit->part == SsdFramePart::TitleBar && !hit->view->blocked() ? hit->view : nullptr;
  }

  bool Cursor::scrollTitleBar(const wlr_pointer_axis_event* event, bool up) {
    const auto& actions = config().appearance.titleBar.actions;
    const auto& action = up ? actions.scrollUp : actions.scrollDown;
    if (!action || (event->delta == 0 && event->delta_discrete == 0)) {
      return false;
    }
    View* target = titleBarWheelTarget();
    if (target == nullptr) {
      return false;
    }
    const double step =
        event->delta_discrete != 0 ? static_cast<double>(event->delta_discrete) / 120.0 : event->delta / 15.0;
    if (m_titleBarWheelView != target || std::signbit(m_titleBarWheelAccum) != std::signbit(step)) {
      m_titleBarWheelAccum = 0.0;
      m_titleBarWheelView = target;
    }
    m_titleBarWheelAccum += step;
    const int notches = static_cast<int>(std::abs(m_titleBarWheelAccum));
    m_titleBarWheelAccum -= std::copysign(static_cast<double>(notches), m_titleBarWheelAccum);
    // An action can reload the config, or close, move or cover the bar the next notch is for.
    const Keybind bind = *action;
    for (int i = 0; i < notches && titleBarWheelTarget() == target; ++i) {
      runTitleBarAction(target, bind);
    }
    return true;
  }

  void Cursor::handleFrame() {
    if (InputCapture* capture = m_server->inputCapture();
        capture != nullptr && capture->captureFrame(monotonicMsec())) {
      return;
    }
    if (Overview* overview = m_server->overview()) {
      overview->handleTouchpadFrame();
    }
    wlr_seat_pointer_notify_frame(m_server->seat()->wlr());
  }

  void Cursor::processMotion(uint32_t timeMsec, double oldX, double oldY, bool allowFocusChange, bool allowHotCorner) {
    if (m_server->screenshots().selecting()) {
      setCompositorCursor(m_server->screenshots().motion());
      return;
    }
    if (allowHotCorner) {
      updateHotCorner();
    } else if (size_t corner = 0; hotCornerAction(&corner) == nullptr || corner != m_hotCornerIndex) {
      // Staying in the same corner keeps its state, so an action that already ran does not run again.
      cancelHotCorner();
    }
    forwardEffectPointer();
    if (const wlr_drag* drag = m_server->seat()->wlr()->drag; drag != nullptr && drag->dropped) {
      return;
    }
    if (auto* grab = std::get_if<ScrollDragGrab>(&m_grab)) {
      if (m_server->lock().active()) {
        m_server->gestures()->endPointerScroll(true, timeMsec);
        resetMode();
      } else {
        m_server->gestures()->updatePointerScroll(m_cursor->x - grab->lastX, m_cursor->y - grab->lastY, timeMsec);
        grab->lastX = m_cursor->x;
        grab->lastY = m_cursor->y;
      }
      return;
    }
    // Overview owns motion: cards follow a drag, panels keep passthrough, and
    // the inert desktop underneath never receives enter/motion or hover focus.
    if (Overview* overview = m_server->overview(); overview != nullptr
        && overview->active()
        && !m_server->lock().active()
        && m_server->seat()->wlr()->drag == nullptr) {
      overview->handleMotion(m_cursor->x, m_cursor->y, timeMsec, m_cursor->x != oldX || m_cursor->y != oldY);
      if (overview->dragging()) {
        clearPointerFocus();
        if (overview->cardDragging()) {
          updateDataDragEdgeScroll();
        }
        return;
      }
      double sx = 0;
      double sy = 0;
      wlr_surface* surface = nullptr;
      LayerSurface* layer = nullptr;
      m_server->focus().viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);
      if (!overview->hasPointerGrab() && overviewPassthroughLayer(layer) && surface != nullptr) {
        setPointerFocus(surface, sx, sy, timeMsec);
        wlr_seat_pointer_notify_motion(m_server->seat()->wlr(), timeMsec, sx, sy);
        return;
      }
      clearPointerFocus();
      if (!m_compositorOwnsCursor) {
        setXcursor("default");
      }
      return;
    }

    if (auto* grab = std::get_if<MoveGrab>(&m_grab)) {
      if (m_server->lock().active()) {
        resetMode();
      } else {
        if (grab->pending) {
          const double dx = m_cursor->x - grab->startX;
          const double dy = m_cursor->y - grab->startY;
          if (dx * dx + dy * dy < kDragThreshold * kDragThreshold) {
            return;
          }
          if (beginTitleBarScroll(*grab, timeMsec)) {
            return;
          }
          if (grab->moveBlocked) {
            // The refused drag stays pending until its release, no longer able to pan or arm a double-click.
            grab->titleBar = false;
            m_lastTitleBarClick = {};
            return;
          }
          beginDrag(*grab);
        }
        processMove();
        updateDropTarget();
        updateDropZonePreview();
        updateDataDragEdgeScroll();
        // A toplevel drag moves a real window while wlroots keeps delivering
        // data-device enter and motion to the surfaces underneath it.
        if (!m_toplevelDrag) {
          return;
        }
      }
    }
    if (std::holds_alternative<FloatingResizeGrab>(m_grab)) {
      if (m_server->lock().active()) {
        resetMode();
      } else {
        processResize();
        return;
      }
    }
    if (std::holds_alternative<TiledResizeGrab>(m_grab)) {
      if (m_server->lock().active()) {
        resetMode();
      } else {
        processResizeTile();
        return;
      }
    }
    if (std::holds_alternative<PendingResizeGrab>(m_grab)) {
      // Motion inside the slop belongs to the deferred press, not to clients
      // or focus-follows-mouse.
      if (!m_server->lock().active()) {
        return;
      }
      resetMode();
    }

    wlr_seat* seat = m_server->seat()->wlr();
    updateDataDragEdgeScroll();
    if (seat->drag == nullptr
        && seat->pointer_state.button_count > 0
        && seat->pointer_state.focused_surface != nullptr) {
      // Keep an implicit grab in the coordinate space established by the press. Re-resolving against the scene
      // would turn compositor-driven window animation into apparent pointer travel and make small clicks look like
      // client drags.
      const double scale = surfaceScale(seat->pointer_state.focused_surface);
      const double sx = seat->pointer_state.sx + ((m_cursor->x - oldX) * scale);
      const double sy = seat->pointer_state.sy + ((m_cursor->y - oldY) * scale);
      wlr_seat_pointer_notify_motion(seat, timeMsec, sx, sy);
      updateConstraintForSurface(seat->pointer_state.focused_surface);
      return;
    }
    updatePointerOutput(allowFocusChange);

    double sx = 0;
    double sy = 0;
    wlr_surface* surface = nullptr;
    LayerSurface* layer = nullptr;
    // One scene walk serves the surface, the title bar and the cursor shape below, until something changes the scene.
    SceneHit hit = m_server->focus().sceneHitAt(m_cursor->x, m_cursor->y);
    View* view = m_server->focus().viewAt(hit, &surface, &sx, &sy, &layer);
    // The previous walk still describes the old position for hover, unless the scene changed since.
    const PointerHit origin = m_pointerHit;
    rememberPointerHit(
        {.x = m_cursor->x, .y = m_cursor->y, .view = view, .surface = surface, .sx = sx, .sy = sy, .layer = layer}
    );

    m_server->focus().notePointerHover(view);
    if (allowFocusChange
        && config().input.focus.followsMouseEnabled()
        && layer == nullptr
        && view != nullptr
        && view->mapped()) {
      view = hoverFocus(view, &surface, &sx, &sy, &layer, oldX, oldY, &hit, &origin);
    }

    if (surface != nullptr) {
      setPointerFocus(surface, sx, sy, timeMsec);
      wlr_seat_pointer_notify_motion(seat, timeMsec, sx, sy);
    } else {
      if (!m_compositorOwnsCursor) {
        setXcursor("default");
      }
      clearPointerFocus();
    }

    // Update the drag icon after seat motion so drop targets are recognized.
    if (seat->drag != nullptr && seat->drag->icon != nullptr) {
      wlr_scene_node_set_position(
          &m_server->sceneRoots().tree(SceneRoot::DragIcon)->node, static_cast<int>(m_cursor->x),
          static_cast<int>(m_cursor->y)
      );
      hit = m_server->focus().sceneHitAt(m_cursor->x, m_cursor->y);
    }

    const auto frameHit = m_server->focus().ssdFrameAt(hit);
    View* frameView = frameHit ? frameHit->view : nullptr;
    if (m_ssdHoverView != frameView && m_ssdHoverView != nullptr && m_ssdHoverView->ssdFrame() != nullptr) {
      m_ssdHoverView->ssdFrame()->setHovered(SsdFramePart::None);
    }
    m_ssdHoverView = frameView;
    if (frameView != nullptr) {
      frameView->ssdFrame()->setHovered(frameHit->part);
    }
    if (m_ssdButtonPress.view != nullptr && m_ssdButtonPress.view->ssdFrame() != nullptr) {
      m_ssdButtonPress.view->ssdFrame()->setPressed(
          frameHit && frameView == m_ssdButtonPress.view && frameHit->part == m_ssdButtonPress.part
              ? m_ssdButtonPress.part
              : SsdFramePart::None
      );
    }
    updateConstraintForSurface(surface);
    updateInteractiveCursor(view, &frameHit);
  }

  void Cursor::updatePointerOutput(bool allowFocusChange) {
    // Crossing outputs updates keyboard / foreign-toplevel focus so clients that follow the
    // focused screen match preferredOutput() / workspace-switch behavior.
    wlr_output* pointerOutput = wlr_output_layout_output_at(m_server->outputs().layout(), m_cursor->x, m_cursor->y);
    if (pointerOutput != m_pointerOutput) {
      m_pointerOutput = pointerOutput;
      // `focused` in the workspaces payload is the active workspace of the cursor's output, so crossing heads changes
      // it even when no workspace activates: a switch to a workspace already active elsewhere only warps the cursor.
      m_server->scheduleIpcWorkspacesEvent();
      wlr_seat* seat = m_server->seat()->wlr();
      if (allowFocusChange
          && config().input.focus.followsMouseEnabled()
          && !wlr_seat_pointer_has_grab(seat)
          && !wlr_seat_keyboard_has_grab(seat)
          && !m_server->lock().active()
          && m_server->focus().exclusiveKeyboardLayer() == nullptr) {
        m_server->focus().refocusExplicit(m_server->outputs().fromWlr(pointerOutput));
      }
    }
  }

  View* Cursor::hoverFocus(
      View* view, wlr_surface** surface, double* sx, double* sy, LayerSurface** layer, double oldX, double oldY,
      SceneHit* hit, const PointerHit* origin
  ) {
    wlr_seat* seat = m_server->seat()->wlr();
    // Hover must preserve a popup's seat grabs. Transferring keyboard focus would cancel the grab and dismiss it.
    // Leave explicit focus actions and outside clicks free to transfer focus through their normal paths.
    if (seat->drag != nullptr
        || wlr_seat_pointer_has_grab(seat)
        || wlr_seat_keyboard_has_grab(seat)
        || m_server->lock().active()
        || *layer != nullptr
        || view == nullptr
        || !view->mapped()) {
      return view;
    }
    Workspace* workspace = view->workspace();
    const bool scrollRefocus = workspace != nullptr && workspace->scrollHoverFocusDeferred();
    if (scrollRefocus) {
      // Keep the refresh through rapid scroll retargets and zero-distance synthetic motion, such as button release.
      if (workspace->arrangePending()
          || workspace->layoutMotionActive()
          || m_server->gestures()->movingContent()
          || (oldX == m_cursor->x && oldY == m_cursor->y)) {
        return view;
      }
      workspace->resumeScrollHoverFocus();
    }
    const bool always = config().input.focus.followsMouse == FollowsMouse::Always;
    const bool layoutMoving =
        (workspace != nullptr && workspace->layoutMotionActive()) || m_server->gestures()->movingContent();
    // Consume the invalidation only after every hover-focus eligibility gate. PointerHover never arms it, so layout
    // motion caused by this focus cannot turn into another focus on the next input event. Sloppy hover refreshes only
    // when the scene put another window under the pointer: focus given to a window elsewhere stays while the pointer
    // remains over the window it was already on. Always hover refocuses on any motion while the layout is at rest.
    const bool invalidated = std::exchange(m_hoverFocusInvalidated, false);
    const View* lastHovered = std::exchange(m_hoverView, view);
    const bool refocus = always ? !layoutMoving : (scrollRefocus || invalidated) && view != lastHovered;
    bool entered = refocus && !hoverKeepsFocus(*view, scrollRefocus);
    // Nothing changed the scene since `view` was found, so the old position only matters when the pointer moved.
    if (!entered && (oldX != m_cursor->x || oldY != m_cursor->y)) {
      if (const PointerHit* old = origin != nullptr ? currentPointerHit(*origin, oldX, oldY) : nullptr) {
        entered = view != old->view;
      } else {
        wlr_surface* oldSurface = nullptr;
        double oldSx = 0;
        double oldSy = 0;
        entered = view != m_server->focus().viewAt(oldX, oldY, &oldSurface, &oldSx, &oldSy);
      }
    }
    // Workspace focus is remembered independently from the seat. A pinned window that kept focus across a workspace
    // switch can own the seat while this view remains its workspace's remembered focus, so only seat-global activation
    // of the window that would take the keyboard (a dialog attached to this one) makes this handoff redundant.
    const bool alreadyFocused = view->inputDelegate()->activated();
    if (entered && alreadyFocused) {
      m_server->focus().notePointerHover(view, true);
    } else if (entered) {
      m_server->focus().focusView(view, FocusReason::PointerHover);
      // Scroll may have moved another surface under the cursor; refresh hit-test for
      // pointer notify only. Keyboard focus stays on the entered view until a real enter.
      const SceneHit refreshed = m_server->focus().sceneHitAt(m_cursor->x, m_cursor->y);
      if (hit != nullptr) {
        *hit = refreshed;
      }
      view = m_server->focus().viewAt(refreshed, surface, sx, sy, layer);
      rememberPointerHit(
          {.x = m_cursor->x, .y = m_cursor->y, .view = view, .surface = *surface, .sx = *sx, .sy = *sy, .layer = *layer}
      );
      m_server->focus().notePointerHover(view);
    }
    return view;
  }

  bool Cursor::hoverKeepsFocus(View& view, bool afterStripScroll) const {
    // Keyboard focus is an escape from rule confinement. While the pointer remains inside that window, hover must not
    // immediately focus it again. A real re-entry (or a click) can still focus it.
    if (ruleConstraintApplies(view)) {
      return true;
    }
    if (afterStripScroll) {
      return false;
    }
    // A transient can open while the pointer remains over its parent. Hover within that ancestor must leave the child
    // focused so the pointer can reach it; crossing back into the ancestor still transfers focus.
    const View* focused = View::fromSurface(m_server->seat()->wlr()->keyboard_state.focused_surface);
    if (focused == nullptr || focused->workspace() != view.workspace()) {
      return false;
    }
    const View* parent = focused->transientParent();
    for (int depth = 0; depth < 16 && parent != nullptr; ++depth, parent = parent->transientParent()) {
      if (parent == &view) {
        return true;
      }
    }
    return false;
  }

  void Cursor::refocusAfterSceneChange() {
    if (config().input.focus.followsMouse != FollowsMouse::Always) {
      return;
    }
    m_sceneRefocusPending = true;
    scheduleSceneRefocus();
  }

  void Cursor::scheduleSceneRefocus() {
    if (!m_sceneRefocusPending || m_sceneRefocusIdle != nullptr) {
      return;
    }
    m_sceneRefocusIdle =
        wl_event_loop_add_idle(wl_display_get_event_loop(m_server->display()), onSceneRefocusIdle, this);
  }

  void Cursor::onSceneRefocusIdle(void* data) {
    auto* self = static_cast<Cursor*>(data);
    self->m_sceneRefocusIdle = nullptr;
    self->applySceneRefocus();
  }

  void Cursor::applySceneRefocus() {
    const Output* output = m_server->outputs().at(m_cursor->x, m_cursor->y);
    if (!m_sceneRefocusPending || config().input.focus.followsMouse != FollowsMouse::Always || output == nullptr) {
      m_sceneRefocusPending = false;
      return;
    }
    // Content still moving keeps the request: the frame that settles it schedules this again.
    if (m_server->animations().activeFor(output)
        || (m_server->gestures() != nullptr && m_server->gestures()->movingContent())) {
      return;
    }
    wlr_surface* surface = nullptr;
    double sx = 0;
    double sy = 0;
    LayerSurface* layer = nullptr;
    View* view = m_server->focus().viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);
    if (Workspace* workspace = view != nullptr ? view->workspace() : nullptr;
        workspace != nullptr && (workspace->arrangePending() || workspace->layoutMotionActive())) {
      return;
    }
    m_sceneRefocusPending = false;
    // The same gates as hover: grabs, lock, exclusive layers, and the overview keep their focus.
    wlr_seat* seat = m_server->seat()->wlr();
    if (!isPassthrough()
        || m_server->screenshots().selecting()
        || m_cursorHidden
        || seat->drag != nullptr
        || seat->pointer_state.button_count != 0
        || wlr_seat_pointer_has_grab(seat)
        || wlr_seat_keyboard_has_grab(seat)
        || m_server->lock().active()
        || m_server->focus().exclusiveKeyboardLayer() != nullptr
        || (m_server->overview() != nullptr && m_server->overview()->active())
        || std::ranges::any_of(m_tools, [](const auto& tool) { return tool->inProximity; })
        || layer != nullptr
        || view == nullptr
        || !view->mapped()) {
      return;
    }
    m_hoverView = view;
    if (!view->inputDelegate()->activated() && !hoverKeepsFocus(*view, false)) {
      m_server->focus().focusView(view, FocusReason::PointerScene);
    }
  }

  View* Cursor::hoverRaiseTarget() const {
    wlr_seat* seat = m_server->seat()->wlr();
    const InputCapture* capture = m_server->inputCapture();
    if (!isPassthrough()
        || m_server->screenshots().selecting()
        || m_cursorHidden
        || seat->drag != nullptr
        || seat->pointer_state.button_count != 0
        || wlr_seat_pointer_has_grab(seat)
        || wlr_seat_keyboard_has_grab(seat)
        || m_server->lock().active()
        || m_server->focus().exclusiveKeyboardLayer() != nullptr
        || (m_server->overview() != nullptr && m_server->overview()->active())
        || m_server->gestures()->movingContent()
        || m_server->overlays().modalVisible()
        || (capture != nullptr && (capture->capabilities() & 2U) != 0)
        || std::ranges::any_of(m_tools, [](const auto& tool) { return tool->tipDown; })) {
      return nullptr;
    }
    double sx = 0;
    double sy = 0;
    wlr_surface* surface = nullptr;
    return m_server->focus().viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy);
  }

  bool Cursor::pointerFocusPinned() const {
    const wlr_seat* seat = m_server->seat()->wlr();
    // A client drag owns the seat grab and moves its own focus, so it is not an
    // implicit grab.
    return seat->drag == nullptr
        && seat->pointer_state.button_count > 0
        && seat->pointer_state.focused_surface != nullptr;
  }

  bool Cursor::pointerContentsStale(const wlr_surface* surface, double sx, double sy) const {
    const wlr_seat* seat = m_server->seat()->wlr();
    if (surface != seat->pointer_state.focused_surface) {
      return true;
    }
    // Compare what the client receives, as wlroots does before sending motion.
    return surface != nullptr
        && (wl_fixed_from_double(sx) != wl_fixed_from_double(seat->pointer_state.sx)
            || wl_fixed_from_double(sy) != wl_fixed_from_double(seat->pointer_state.sy));
  }

  void Cursor::setPointerFocus(wlr_surface* surface, double sx, double sy, uint32_t timeMsec) {
    if (m_server->screenshots().selecting()) {
      return;
    }
    // Compositor warps and refreshes run while the cursor is hidden; none of them may hand pointer focus to the
    // surface under the invisible cursor. The constrained surface is the exception: the locking client keeps its
    // focus across hides so the lock is not stranded, but a warp elsewhere still releases it.
    if (m_cursorHidden && (m_activeConstraint == nullptr || surface != m_activeConstraint->surface)) {
      clearPointerFocus();
      return;
    }
    // A tile's edge band inside its window is the compositor's: the window neither sees the pointer there nor sets its
    // cursor over the resize arrows.
    if (surface == nullptr || (!windowDragFor(BTN_LEFT) && tiledEdgeAtPointer())) {
      clearPointerFocus();
      return;
    }
    if (pointerFocusPinned()) {
      return;
    }
    wlr_seat* seat = m_server->seat()->wlr();
    // Drop placement can change the scene before wlroots releases its grab.
    // Retargeting then would invalidate the offer the recipient must finish.
    if (seat->drag != nullptr && seat->drag->dropped) {
      return;
    }
    if (surface == seat->pointer_state.focused_surface) {
      wlr_seat_pointer_notify_motion(seat, timeMsec, sx, sy);
    } else {
      wlr_seat_pointer_notify_enter(seat, surface, sx, sy);
    }
  }

  void Cursor::clearPointerFocus() {
    if (pointerFocusPinned()) {
      return;
    }
    wlr_seat_pointer_notify_clear_focus(m_server->seat()->wlr());
  }

  void Cursor::clearPointerFocusOverridingGrab() { wlr_seat_pointer_clear_focus(m_server->seat()->wlr()); }

  void Cursor::refreshPointerFocus() {
    if (InputCapture* capture = m_server->inputCapture(); capture != nullptr && (capture->capabilities() & 2U) != 0) {
      return;
    }
    double sx = 0;
    double sy = 0;
    wlr_surface* surface = nullptr;
    LayerSurface* layer = nullptr;
    View* view = m_server->focus().viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);
    m_server->focus().notePointerHover(view);
    if (const Overview* overview = m_server->overview(); overview != nullptr
        && overview->active()
        && !m_server->lock().active()
        && (overview->hasPointerGrab() || !overviewPassthroughLayer(layer))) {
      surface = nullptr;
    }
    const bool stale = !pointerFocusPinned() && pointerContentsStale(surface, sx, sy);
    setPointerFocus(surface, sx, sy, monotonicMsec());
    if (stale) {
      wlr_seat_pointer_notify_frame(m_server->seat()->wlr());
    }
  }

  void Cursor::refreshPointerContents(const Output* output) {
    if (m_server->screenshots().selecting()) {
      return;
    }
    // A pending scene refocus checks for itself whether the content under the pointer has settled.
    scheduleSceneRefocus();
    wlr_seat* seat = m_server->seat()->wlr();
    if (output == nullptr
        || m_cursorHidden
        || std::ranges::any_of(m_tools, [](const auto& tool) { return tool->inProximity; })
        || wlr_output_layout_output_at(m_server->outputs().layout(), m_cursor->x, m_cursor->y) != output->wlr()) {
      return;
    }
    if (seat->drag != nullptr) {
      updateDataDragEdgeScroll();
      if (seat->drag->dropped) {
        return;
      }
      if (m_server->lock().active()) {
        wlr_seat_pointer_notify_clear_focus(seat);
        wlr_seat_pointer_notify_frame(seat);
        return;
      }
      double sx = 0;
      double sy = 0;
      wlr_surface* surface = nullptr;
      // The notify APIs route through the data-device grab, so layout movement under a still pointer updates the
      // drop focus instead of only base pointer focus.
      m_server->focus().viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy);
      if (surface != nullptr) {
        const uint32_t timeMsec = monotonicMsec();
        wlr_seat_pointer_notify_enter(seat, surface, sx, sy);
        wlr_seat_pointer_notify_motion(seat, timeMsec, sx, sy);
      } else {
        wlr_seat_pointer_notify_clear_focus(seat);
      }
      wlr_seat_pointer_notify_frame(seat);
      return;
    }
    if (tiledMoveDragActive()) {
      // The compositor owns drop targeting during a window move; client pointer focus stays suspended.
      updateDataDragEdgeScroll();
      updateDropTarget();
      return;
    }
    // A held button keeps an implicit grab in the coordinate space of its press.
    if (!isPassthrough() || seat->pointer_state.button_count != 0) {
      return;
    }
    // Content still in motion would flicker hover state on every frame. The next press resolves it regardless.
    if (!m_server->lock().active()
        && ((m_server->overview() != nullptr && m_server->overview()->active())
            || m_server->animations().activeFor(output)
            || (m_server->gestures() != nullptr && m_server->gestures()->movingContent()))) {
      return;
    }

    double sx = 0;
    double sy = 0;
    wlr_surface* surface = nullptr;
    LayerSurface* layer = nullptr;
    View* view = nullptr;
    // A frame where only the cursor moved finds the scene as the motion left it, with nothing new under the pointer.
    if (const PointerHit* known = currentPointerHit(m_pointerHit, m_cursor->x, m_cursor->y)) {
      view = known->view;
      surface = known->surface;
      sx = known->sx;
      sy = known->sy;
      layer = known->layer;
    } else {
      view = m_server->focus().viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);
      rememberPointerHit(
          {.x = m_cursor->x, .y = m_cursor->y, .view = view, .surface = surface, .sx = sx, .sy = sy, .layer = layer}
      );
    }
    m_server->focus().notePointerHover(view);
    if (!pointerContentsStale(surface, sx, sy)) {
      return;
    }
    if (surface != nullptr) {
      setPointerFocus(surface, sx, sy, monotonicMsec());
    } else {
      if (!m_compositorOwnsCursor) {
        setXcursor("default");
      }
      clearPointerFocus();
    }
    wlr_seat_pointer_notify_frame(m_server->seat()->wlr());
    updateConstraintForSurface(surface);
    updateInteractiveCursor(view);
  }

  void Cursor::updateInteractiveCursor(View* under, const std::optional<SsdFrameHit>* frameHit) {
    if (m_server->lock().active()) {
      setCompositorCursor(nullptr);
      return;
    }
    // The overview owns the cursor ahead of desktop resize and hover hints (pinned by overview/card_close_button).
    if (const Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      setCompositorCursor(overview->desiredCursor());
      return;
    }

    uint32_t resizeEdges = 0;
    if (const auto* grab = std::get_if<FloatingResizeGrab>(&m_grab)) {
      resizeEdges = grab->edges;
    } else if (const auto* grab = std::get_if<TiledResizeGrab>(&m_grab)) {
      resizeEdges = grab->edges;
    } else if (const auto* grab = std::get_if<PendingResizeGrab>(&m_grab)) {
      resizeEdges = grab->edges;
    }
    if (resizeEdges != 0) {
      const char* name = wlr_xcursor_get_resize_name(static_cast<enum wlr_edges>(resizeEdges));
      setCompositorCursor(name != nullptr ? name : "default");
      return;
    }
    if (const auto* grab = std::get_if<MoveGrab>(&m_grab)) {
      if (!grab->pending) {
        setCompositorCursor("grabbing");
      }
      return;
    }

    // Hover hints the edges a resize drag will take; a move shows its cursor once the drag starts.
    if (under != nullptr && under->mapped() && resizeDragReady()) {
      const uint32_t edges = hoverResizeEdges(under);
      if (edges != 0) {
        const char* name = wlr_xcursor_get_resize_name(static_cast<enum wlr_edges>(edges));
        setCompositorCursor(name != nullptr ? name : "default");
        return;
      }
    }

    if (!windowDragFor(BTN_LEFT)) {
      if (const auto hit = frameHit != nullptr ? *frameHit : m_server->focus().ssdFrameAt(m_cursor->x, m_cursor->y)) {
        const char* name = "default";
        if (hit->part == SsdFramePart::Resize) {
          name = wlr_xcursor_get_resize_name(static_cast<enum wlr_edges>(hit->edges));
        } else if (
            !hit->view->blocked()
            && (hit->part == SsdFramePart::Close
                || hit->part == SsdFramePart::Minimize
                || (hit->part == SsdFramePart::Maximize && hit->view->ssdFrame()->maximizeEnabled()))
        ) {
          name = "pointer";
        }
        setCompositorCursor(name != nullptr ? name : "default");
        return;
      }
      if (const auto hit = tiledEdgeAtPointer()) {
        const char* name = wlr_xcursor_get_resize_name(static_cast<enum wlr_edges>(hit->edges));
        setCompositorCursor(name != nullptr ? name : "default");
        return;
      }
    }
    setCompositorCursor(nullptr);
  }

  void Cursor::refreshInteractiveCursor() {
    if (m_server->screenshots().selecting()) {
      return;
    }
    if (!isPassthrough()) {
      updateInteractiveCursor(grabbedView());
      return;
    }
    double sx = 0;
    double sy = 0;
    wlr_surface* surface = nullptr;
    View* view = m_server->focus().viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy);
    updateInteractiveCursor(view);
  }

  void Cursor::processResizeTile() {
    auto* grab = std::get_if<TiledResizeGrab>(&m_grab);
    if (grab == nullptr
        || grab->workspace == nullptr
        || grab->workspace->group() == nullptr
        || grab->workspace->group()->output() == nullptr
        || grab->view == nullptr
        || grab->session == nullptr) {
      resetMode();
      return;
    }
    if (grab->session->ownerLayout() != &grab->workspace->layout()) {
      resetMode();
      return;
    }
    const wlr_box usable = grab->workspace->tiledArea();
    grab->session->applyDelta(m_cursor->x - grab->startX, m_cursor->y - grab->startY, usable);
    grab->view->setMaximizedState(false);
    grab->workspace->markArrange(false);
  }

} // namespace umbriel
