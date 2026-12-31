#include "input/cursor.h"

#include "config/config.h"
#include "core/animation_clock.h"
#include "core/event_time.h"
#include "core/seat_focus.h"
#include "core/session_state.h"
#include "focus/focus_manager.h"
#include "focus/hit_test.h"
#include "input/bindings.h"
#include "input/gestures.h"
#include "input/input_activity.h"
#include "input/input_capture.h"
#include "input/seat.h"
#include "input/window_drag.h"
#include "layer/layer_surfaces.h"
#include "layout/layout.h"
#include "output/output.h"
#include "output/output_zoom.h"
#include "overview/overview.h"
#include "scene/desktop_outputs.h"
#include "scene/effect_registry.h"
#include "scene/scene_roots.h"
#include "scene/screenshot_selection.h"
#include "scene/ssd_frame.h"
#include "view/pointer_hold.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <cmath>
#include <linux/input-event-codes.h>
#include <utility>

namespace umbriel {

  void Cursor::Destroy::operator()(wlr_cursor* cursor) const { wlr_cursor_destroy(cursor); }

  Cursor::Cursor(
      SessionContext session, SceneContext scene, InputTargets targets, InputPath path, Gestures& gestures, Hooks hooks
  )
      : m_session(session), m_scene(scene), m_targets(targets), m_path(path), m_gestures(gestures),
        m_hooks(std::move(hooks)), m_cursor(wlr_cursor_create()),
        m_image(
            wlr(), wl_display_get_event_loop(session.seat.seat()->display), session.seat,
            CursorImage::Hooks{
                .visibilityChanged =
                    [this] {
                      forwardEffectPointer();
                      if (m_image.visible()) {
                        return;
                      }
                      m_targets.focus.notePointerHover(nullptr);
                      // An invisible cursor must not keep a client looking pointed at: drop pointer focus so the
                      // surface under it receives leave and stops drawing hover state. A pointer constraint (a game's
                      // lock or confinement) owns that focus instead: clearing it would strand the lock and churn
                      // leave/enter on every hide, so PointerFocus keeps focus on the constrained surface while hidden.
                      if (m_constraints.active() == nullptr) {
                        m_focus.clear();
                      }
                    },
                .restored = [this] { m_focus.refresh(); },
                .themeChanged = m_hooks.themeChanged,
                .fromXwayland = m_hooks.fromXwayland,
            }
        ),
        m_lastHit(scene.roots.scene(), session.state), m_constraints(*this, session, targets, path.seat),
        m_focus(*this, session, targets, path), m_hover(*this, session, targets, scene.clock, gestures),
        m_hotZones(*wlr(), session, targets, m_hover, path.bindings), m_tiledEdges(targets, scene.roots),
        m_grab(*this, session, scene, targets, gestures), m_dragEdgeScroll(*wlr(), session, targets, m_grab),
        m_frameControls(*this, session, targets, path.bindings), m_wheel(*this, session, targets, path),
        m_buttons(*this, session, targets, path, m_hooks.buttons), m_dwell(*wlr(), session, scene.effects, m_buttons),
        m_touchPoints(*this, session, targets, path), m_tabletTools(*this, session, targets, path) {
    wlr_cursor_attach_output_layout(wlr(), m_targets.outputs.layout());
    auto& events = wlr()->events;
    m_motion.notify = onMotion;
    wl_signal_add(&events.motion, &m_motion);
    m_motionAbsolute.notify = onMotionAbsolute;
    wl_signal_add(&events.motion_absolute, &m_motionAbsolute);
    m_button.notify = onButton;
    wl_signal_add(&events.button, &m_button);
    m_axis.notify = onAxis;
    wl_signal_add(&events.axis, &m_axis);
    m_frame.notify = onFrame;
    wl_signal_add(&events.frame, &m_frame);
  }

  Cursor::~Cursor() {
    for (wl_listener* listener : {&m_motion, &m_motionAbsolute, &m_button, &m_axis, &m_frame}) {
      wl_list_remove(&listener->link);
    }
  }

  void Cursor::attachInputDevice(wlr_input_device* device) { wlr_cursor_attach_input_device(wlr(), device); }

  void Cursor::forgetAbsoluteDevice(const wlr_input_device* device) {
    m_buttons.forgetSource(device);
    m_constraints.forgetDevice(device);
  }

  void Cursor::forgetView(const View* view) {
    m_grab.forgetView(view);
    m_wheel.forgetView(view);
    m_buttons.forgetView(view);
    m_frameControls.forgetView(view);
    m_hover.forgetView(view);
  }

  void Cursor::handleDataDragStarted() {
    m_targets.focus.notePointerHover(nullptr);
    m_dragEdgeScroll.update();
  }

  void Cursor::handleDataDragEnded() {
    m_dragEdgeScroll.cancel();
    m_path.selection.resume();
  }

  void Cursor::applyConfig() {
    m_image.applyConfig();
    m_hotZones.applyConfig();
    m_dwell.applyConfig();
  }

  void Cursor::noteActivity() {
    if (!m_path.capture.capturesPointer()) {
      m_image.show();
    }
  }

  void Cursor::forwardEffectPointer() const {
    for (DesktopOutput* output : m_targets.outputs.all()) {
      Output::from(output)->zoom().pointerMoved(wlr()->x, wlr()->y);
    }
    if (m_scene.effects.cursorEffectActive()) {
      m_scene.effects.pointerMoved(wlr()->x, wlr()->y, m_image.visible());
    }
  }

  void Cursor::handleOutputLayoutChange() {
    m_constraints.forgetDevices();
    wlr_output_layout* layout = m_targets.outputs.layout();
    if (!m_placedOnOutput && !wl_list_empty(&layout->outputs)) {
      // Start on the first output's center rather than the layout origin corner.
      m_placedOnOutput = true;
      const wlr_output_layout_output* first = nullptr;
      first = wl_container_of(layout->outputs.next, first, link);
      wlr_box box{};
      wlr_output_layout_get_box(layout, first->output, &box);
      wlr_cursor_warp(wlr(), nullptr, box.x + box.width / 2.0, box.y + box.height / 2.0);
    }
    m_scene.effects.forgetPointerOutput();
    forwardEffectPointer();
  }

  std::optional<SurfacePoint> Cursor::surfacePointAt(wlr_surface* surface, double lx, double ly) const {
    return umbriel::surfacePointAt(m_scene.roots.scene(), surface, surfaceScale(surface), lx, ly);
  }

  std::optional<TiledEdges::Hit> Cursor::tiledEdge() const {
    if (!config().input.tiledEdgeResize
        || m_targets.desktop.layers.exclusiveKeyboard() != nullptr
        || m_focus.pinned()
        || m_constraints.active() != nullptr) {
      return std::nullopt;
    }
    return m_tiledEdges.at(wlr()->x, wlr()->y);
  }

  void Cursor::warpToPreservingFocus(double lx, double ly) { warpTo(lx, ly, false); }

  wlr_box Cursor::viewTargetBox(View& view) {
    DesktopOutput* output = view.currentOutput();
    if (output == nullptr) {
      return {};
    }
    wlr_box outputBox{};
    wlr_output_layout_get_box(m_targets.outputs.layout(), output->wlr(), &outputBox);
    if (outputBox.width <= 0 || outputBox.height <= 0) {
      return {};
    }

    wlr_box target = view.presentation().box();
    Workspace* workspace = view.workspace();
    if (view.role().scheduledFullscreen()) {
      target = outputBox;
    } else if (view.maximize().toEdges()) {
      target = output->usableArea();
    } else if (view.placement().tiled() && workspace != nullptr) {
      // A focus or move may have updated the scrolling offset and marked the layout stale. Flush it before reading the
      // final logical target, while leaving its visual transition animated.
      workspace->flushArrange();
      target = workspace->layout().targetBox(&view);
    } else {
      target.x = view.motion().targetX();
      target.y = view.motion().targetY();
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
      if (const DesktopOutput* output = view.currentOutput(); output != nullptr) {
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
    const wlr_box visible = visibleWarpBox(m_targets.outputs.layout(), view, target);
    warpToPreservingFocus(visible.x + visible.width / 2.0, visible.y + visible.height / 2.0);
    return true;
  }

  void Cursor::warpTo(double lx, double ly, bool allowFocusChange) {
    // A compositor warp is not pointer activity: a cursor hidden by typing or inactivity stays hidden at its new
    // position until the user touches a pointing device.
    if (m_image.visible()) {
      noteActivity();
    }
    const Motion motion{.oldX = wlr()->x, .oldY = wlr()->y, .allowFocusChange = allowFocusChange};
    wlr_cursor_warp(wlr(), nullptr, lx, ly);
    processMotion(monotonicMsec(), motion);
    if (!allowFocusChange) {
      const SurfaceHit hit = m_targets.hitTest.viewAt(wlr()->x, wlr()->y);
      if (hit.layer == nullptr && hit.view != nullptr) {
        m_hover.noteCarriedTo(hit.view);
      }
    }
  }

  void Cursor::warpPointerForClient(
      wlr_surface* surface, wlr_seat_client* seatClient, double sx, double sy, uint32_t serial
  ) {
    wlr_seat* seat = m_session.seat.seat();
    // wlroots does not keep the enter serial, so this accepts any recent serial the client received from the seat.
    if (seat->pointer_state.focused_surface != surface
        || seat->pointer_state.focused_client != seatClient
        || !wlr_seat_client_validate_event_serial(seatClient, serial)) {
      return;
    }
    if (m_session.state.hidden()
        || m_path.selection.selecting()
        || !m_grab.isPassthrough()
        || m_targets.desktop.overview.active()
        || seat->drag != nullptr
        || m_path.capture.capturesPointer()) {
      return;
    }
    // Hovering a background window must not let it pull the pointer away from the focused one. A button held on the
    // surface is the user's own interaction with it.
    const bool pinned = m_focus.pinned();
    if (!pinned && !sameConstraintWindow(seat->keyboard_state.focused_surface, surface)) {
      return;
    }
    if (sx < 0.0 || sy < 0.0 || sx >= surface->current.width || sy >= surface->current.height) {
      return;
    }
    if (m_constraints.refreshLock() || !m_constraints.allows(surface, sx, sy)) {
      return;
    }

    // An implicit grab keeps the coordinate space of its press. Otherwise the surface may have moved under a still
    // pointer since the client last saw a position, so measure from where the pointer is on it now.
    SurfacePoint from{.sx = seat->pointer_state.sx, .sy = seat->pointer_state.sy};
    if (!pinned) {
      const SurfaceHit hit = m_targets.hitTest.viewAt(wlr()->x, wlr()->y);
      if (hit.surface != surface) {
        return;
      }
      from = {.sx = hit.sx, .sy = hit.sy};
    }
    const double scale = surfaceScale(surface);
    // Rounding under a fractional Xwayland scale must not put a whole coordinate just outside the surface's edge.
    const auto snap = [](double value) {
      const double whole = std::round(value);
      return std::abs(value - whole) < 1e-6 ? whole : value;
    };
    const double lx = snap(wlr()->x + ((sx - from.sx) / scale));
    const double ly = snap(wlr()->y + ((sy - from.sy) / scale));
    if (!wlr_output_layout_contains_point(m_targets.outputs.layout(), nullptr, lx, ly)) {
      return;
    }
    if (const auto bounds = m_constraints.ruleBounds(); bounds && !wlr_box_contains_point(&*bounds, lx, ly)) {
      return;
    }
    if (!pinned && m_targets.hitTest.viewAt(lx, ly).surface != surface) {
      return;
    }

    // A client must not run the user's hot corner actions, nor change which window has focus.
    const Motion motion{.oldX = wlr()->x, .oldY = wlr()->y, .allowFocusChange = false, .allowHotCorner = false};
    wlr_cursor_warp(wlr(), nullptr, lx, ly);
    processMotion(monotonicMsec(), motion);
    wlr_seat_pointer_notify_frame(seat);
  }

  void Cursor::releaseRuleConfinement(View& view) {
    m_hover.keepFocusAway();
    m_constraints.releaseRule(view);
  }

  void Cursor::noteWarp() {
    forwardEffectPointer();
    m_lastHit.forget();
    m_hover.crossOutput(false);
  }

  void Cursor::onMotion(wl_listener* listener, void* data) {
    Cursor* self;
    self = wl_container_of(listener, self, m_motion);
    self->handleMotion(*static_cast<wlr_pointer_motion_event*>(data));
  }

  void Cursor::onMotionAbsolute(wl_listener* listener, void* data) {
    Cursor* self;
    self = wl_container_of(listener, self, m_motionAbsolute);
    self->handleMotionAbsolute(*static_cast<wlr_pointer_motion_absolute_event*>(data));
  }

  void Cursor::onButton(wl_listener* listener, void* data) {
    Cursor* self;
    self = wl_container_of(listener, self, m_button);
    self->handleButton(*static_cast<wlr_pointer_button_event*>(data));
  }

  void Cursor::onAxis(wl_listener* listener, void* data) {
    Cursor* self;
    self = wl_container_of(listener, self, m_axis);
    self->m_wheel.handle(*static_cast<wlr_pointer_axis_event*>(data));
  }

  void Cursor::onFrame(wl_listener* listener, void* /*data*/) {
    Cursor* self;
    self = wl_container_of(listener, self, m_frame);
    self->handleFrame();
  }

  void Cursor::handleMotion(const wlr_pointer_motion_event& event) {
    wlr_input_device* device = &event.pointer->base;
    noteActivity();
    m_path.activity.noteStarted();

    if (m_path.selection.selecting()) {
      wlr_cursor_move(wlr(), device, event.delta_x, event.delta_y);
      m_image.setOverride(m_path.selection.motion());
      return;
    }

    // Ahead of relative-pointer broadcasts, pointer constraints, and output clamping, so a barrier crossing sees the
    // unclipped motion and its overshoot.
    if (m_path.capture.observesPointer(device)) {
      if (m_path.capture.captureMotion(wlr()->x, wlr()->y, event.delta_x, event.delta_y, canCaptureInput())) {
        return;
      }
    } else if (m_path.capture.capturesPointer()) {
      return;
    }

    m_path.seat.sendRelativeMotion(event.time_msec, event.delta_x, event.delta_y, event.unaccel_dx, event.unaccel_dy);

    if (m_constraints.refreshLock()) {
      m_hotZones.resetEdges();
      m_constraints.noteRelativeMotion();
      return;
    }

    double dx = event.delta_x;
    double dy = event.delta_y;
    if (!m_constraints.confine(&dx, &dy)) {
      m_hotZones.resetEdges();
      return;
    }

    const double requestedDx = dx;
    const double requestedDy = dy;
    m_constraints.confineToRule(&dx, &dy);
    m_grab.promotePendingResize(wlr()->x + dx, wlr()->y + dy);
    const Motion motion{.oldX = wlr()->x, .oldY = wlr()->y};
    wlr_cursor_move(wlr(), device, dx, dy);
    if (m_constraints.active() == nullptr && dx == requestedDx && dy == requestedDy) {
      m_hotZones.pushEdge(dx, dy, motion.oldX, motion.oldY);
    } else {
      m_hotZones.resetEdges();
    }
    processMotion(event.time_msec, motion);
    m_dwell.pointerMoved(pointerBusy());
  }

  void Cursor::handleMotionAbsolute(const wlr_pointer_motion_absolute_event& event) {
    wlr_input_device* device = &event.pointer->base;
    noteActivity();
    m_path.activity.noteStarted();
    m_hotZones.resetEdges();
    double lx = 0;
    double ly = 0;
    wlr_cursor_absolute_to_layout_coords(wlr(), device, event.x, event.y, &lx, &ly);
    if (m_path.selection.selecting()) {
      m_constraints.selectionMotion(device, lx, ly);
      wlr_cursor_warp_closest(wlr(), device, lx, ly);
      m_image.setOverride(m_path.selection.motion());
      return;
    }
    const bool locked = m_constraints.refreshLock();

    if (m_path.capture.observesPointer(device)) {
      if (m_path.capture.captureAbsoluteMotion(wlr()->x, wlr()->y, lx, ly, canCaptureInput(), device)) {
        return;
      }
    } else if (m_path.capture.capturesPointer()) {
      return;
    }

    if (locked) {
      m_constraints.lockedAbsoluteMotion(device, event.time_msec, lx, ly);
      return;
    }

    const Motion motion{.oldX = wlr()->x, .oldY = wlr()->y};
    double dx = lx - wlr()->x;
    double dy = ly - wlr()->y;
    if (!m_constraints.confine(&dx, &dy)) {
      return;
    }
    m_constraints.confineToRule(&dx, &dy);
    m_grab.promotePendingResize(wlr()->x + dx, wlr()->y + dy);
    wlr_cursor_move(wlr(), device, dx, dy);
    processMotion(event.time_msec, motion);
    m_dwell.pointerMoved(pointerBusy());
  }

  void Cursor::handleButton(const wlr_pointer_button_event& event) {
    const wlr_input_device* device = &event.pointer->base;
    if (!m_path.capture.capturesPointer()) {
      m_dwell.deviceButton(event.button, event.state == WL_POINTER_BUTTON_STATE_PRESSED);
      m_buttons.handle(device, event.time_msec, event.button, event.state);
      return;
    }
    m_path.activity.noteContinued();
    if (event.state == WL_POINTER_BUTTON_STATE_RELEASED) {
      m_buttons.forgetRelease(device, event.button);
    }
    if (m_path.capture.observesPointer(device)) {
      m_path.capture.captureButton(event.button, event.state == WL_POINTER_BUTTON_STATE_PRESSED);
    }
  }

  void Cursor::handleFrame() {
    if (m_path.capture.captureFrame()) {
      return;
    }
    m_targets.desktop.overview.navigation().frame();
    wlr_seat_pointer_notify_frame(m_session.seat.seat());
  }

  bool Cursor::pointerBusy() const {
    const wlr_seat* seat = m_session.seat.seat();
    return !m_grab.isPassthrough()
        || m_frameControls.holdsButton()
        || m_buttons.switcherHeld()
        || seat->pointer_state.button_count != 0
        || seat->drag != nullptr
        || m_targets.desktop.overview.hasPointerPress();
  }

  bool Cursor::canCaptureInput() const {
    wlr_seat* seat = m_session.seat.seat();
    return !pointerBusy()
        && wl_list_empty(&seat->touch_state.touch_points)
        && m_session.state.interactive()
        && !m_hooks.modalVisible()
        && m_constraints.active() == nullptr
        && !m_gestures.movingContent()
        && !m_targets.desktop.overview.active()
        && !wlr_seat_keyboard_has_grab(seat);
  }

  bool Cursor::rests() const {
    wlr_seat* seat = m_session.seat.seat();
    return m_grab.isPassthrough()
        && !m_path.selection.selecting()
        && m_image.visible()
        && seat->drag == nullptr
        && seat->pointer_state.button_count == 0
        && !wlr_seat_pointer_has_grab(seat)
        && !wlr_seat_keyboard_has_grab(seat)
        && !m_session.state.hidden()
        && m_targets.desktop.layers.exclusiveKeyboard() == nullptr
        && !m_targets.desktop.overview.active();
  }

  View* Cursor::hoverRaiseTarget() const {
    if (!rests()
        || m_gestures.movingContent()
        || m_hooks.modalVisible()
        || m_path.capture.capturesPointer()
        || m_tabletTools.tipDown()) {
      return nullptr;
    }
    return m_targets.hitTest.viewAt(wlr()->x, wlr()->y).view;
  }

  SelectionInput Cursor::selectionInput() const {
    wlr_seat* seat = m_session.seat.seat();
    if (m_path.capture.active() || m_hooks.approvalPending() || !wl_list_empty(&seat->touch_state.touch_points)) {
      return SelectionInput::Blocked;
    }
    if (seat->drag != nullptr) {
      return seat->drag->grab_type == WLR_DRAG_GRAB_KEYBOARD_POINTER ? SelectionInput::WaitForRelease
                                                                     : SelectionInput::Blocked;
    }
    if ((wlr_seat_pointer_has_grab(seat) || wlr_seat_keyboard_has_grab(seat)) && !m_hooks.popupGrabbed()) {
      return SelectionInput::Blocked;
    }
    return pointerBusy() ? SelectionInput::WaitForRelease : SelectionInput::Ready;
  }

  void Cursor::beginSelection() {
    // The frozen frame is already captured. Settle the interrupted swipe before it loses its end event.
    m_gestures.cancelActive();
    m_dwell.cancel();
    m_targets.desktop.overview.navigation().cancel();
    m_hotZones.cancelCorner();
    if (!m_constraints.beginSelection()) {
      m_focus.clear();
    }
    updateRegionCursor();
  }

  void Cursor::updateRegionCursor() {
    if (m_path.selection.selecting()) {
      noteActivity();
      m_image.setOverride(m_path.selection.motion());
    } else {
      m_constraints.endSelection();
      m_image.setOverride(nullptr);
      m_focus.refresh();
      // Also picks up a constraint requested while the selection held the pointer focus.
      m_constraints.update(m_session.seat.seat()->pointer_state.focused_surface);
    }
  }

  void Cursor::setInputCaptured(bool captured) {
    if (captured) {
      m_dwell.cancel();
      m_hotZones.cancelCorner();
      m_focus.clear();
      m_image.hide();
    } else {
      noteActivity();
      m_focus.refresh();
    }
  }

  void Cursor::replayMotion(uint32_t timeMsec) {
    processMotion(timeMsec, {.oldX = wlr()->x, .oldY = wlr()->y, .allowFocusChange = false});
  }

  void Cursor::processMotion(uint32_t timeMsec, const Motion& motion) {
    if (m_path.selection.selecting()) {
      m_image.setOverride(m_path.selection.motion());
      return;
    }
    if (motion.allowHotCorner) {
      m_hotZones.updateCorner();
    } else {
      m_hotZones.leaveCorner();
    }
    forwardEffectPointer();
    const wlr_drag* drag = m_session.seat.seat()->drag;
    if ((drag != nullptr && drag->dropped) || m_grab.scrollMotion(timeMsec)) {
      return;
    }
    if (m_targets.desktop.overview.active() && !m_session.state.hidden() && drag == nullptr) {
      moveInOverview(timeMsec, motion);
    } else if (!m_grab.motion(timeMsec)) {
      moveOnDesktop(timeMsec, motion);
    }
  }

  void Cursor::moveInOverview(uint32_t timeMsec, const Motion& motion) {
    Overview& overview = m_targets.desktop.overview;
    overview.handleMotion(wlr()->x, wlr()->y, timeMsec, wlr()->x != motion.oldX || wlr()->y != motion.oldY);
    if (overview.dragging()) {
      m_focus.clear();
      if (overview.cardDrag().active()) {
        m_dragEdgeScroll.update();
      }
      return;
    }
    const SurfaceHit hit = m_targets.hitTest.viewAt(wlr()->x, wlr()->y);
    if (!overview.hasPointerGrab() && overviewPassthroughLayer(hit.layer) && hit.surface != nullptr) {
      m_focus.set(hit, timeMsec);
      wlr_seat_pointer_notify_motion(m_session.seat.seat(), timeMsec, hit.sx, hit.sy);
      return;
    }
    m_focus.clear();
    m_image.setDefault();
  }

  void Cursor::moveOnDesktop(uint32_t timeMsec, const Motion& motion) {
    wlr_seat* seat = m_session.seat.seat();
    m_dragEdgeScroll.update();
    if (m_focus.pinned()) {
      // Keep an implicit grab in the coordinate space established by the press. Re-resolving against the scene
      // would turn compositor-driven window animation into apparent pointer travel and make small clicks look like
      // client drags.
      const double scale = surfaceScale(seat->pointer_state.focused_surface);
      const double sx = seat->pointer_state.sx + ((wlr()->x - motion.oldX) * scale);
      const double sy = seat->pointer_state.sy + ((wlr()->y - motion.oldY) * scale);
      wlr_seat_pointer_notify_motion(seat, timeMsec, sx, sy);
      m_constraints.update(seat->pointer_state.focused_surface);
      return;
    }
    m_hover.crossOutput(motion.allowFocusChange);

    // One scene walk serves the surface, the title bar and the cursor shape below, until something changes the scene.
    SceneHit hit = m_targets.hitTest.sceneHitAt(wlr()->x, wlr()->y);
    SurfaceHit pointed = m_targets.hitTest.viewAt(hit);
    // The previous walk still describes the old position for hover, unless the scene changed since.
    const PointerHit::Found origin = m_lastHit.last();
    m_lastHit.remember(wlr()->x, wlr()->y, pointed);

    m_targets.focus.notePointerHover(pointed.view);
    if (motion.allowFocusChange
        && config().input.focus.followsMouseEnabled()
        && pointed.layer == nullptr
        && pointed.view != nullptr
        && pointed.view->mapped()) {
      pointed = m_hover.follow(pointed, {.oldX = motion.oldX, .oldY = motion.oldY, .origin = &origin}, &hit);
    }

    if (pointed.surface != nullptr) {
      m_focus.set(pointed, timeMsec);
      wlr_seat_pointer_notify_motion(seat, timeMsec, pointed.sx, pointed.sy);
    } else {
      m_image.setDefault();
      m_focus.clear();
    }

    // Update the drag icon after seat motion so drop targets are recognized.
    if (seat->drag != nullptr && seat->drag->icon != nullptr) {
      wlr_scene_node_set_position(
          &m_scene.roots.tree(SceneRoot::DragIcon)->node, static_cast<int>(wlr()->x), static_cast<int>(wlr()->y)
      );
      hit = m_targets.hitTest.sceneHitAt(wlr()->x, wlr()->y);
    }

    const auto frameHit = m_targets.hitTest.ssdFrameAt(hit);
    m_frameControls.hover(frameHit);
    m_constraints.update(pointed.surface);
    updateInteractiveCursor(pointed.view, &frameHit);
  }

  // The notify APIs route through the data-device grab, so layout movement under a still pointer updates the
  // drop focus instead of only base pointer focus.
  void Cursor::refreshDragContents() {
    wlr_seat* seat = m_session.seat.seat();
    m_dragEdgeScroll.update();
    if (seat->drag->dropped) {
      return;
    }
    const SurfaceHit hit = m_session.state.hidden() ? SurfaceHit{} : m_targets.hitTest.viewAt(wlr()->x, wlr()->y);
    if (hit.surface != nullptr) {
      wlr_seat_pointer_notify_enter(seat, hit.surface, hit.sx, hit.sy);
      wlr_seat_pointer_notify_motion(seat, monotonicMsec(), hit.sx, hit.sy);
    } else {
      wlr_seat_pointer_notify_clear_focus(seat);
    }
    wlr_seat_pointer_notify_frame(seat);
  }

  void Cursor::refreshPointerContents(const DesktopOutput* output) {
    if (m_path.selection.selecting()) {
      return;
    }
    // A pending scene refocus checks for itself whether the content under the pointer has settled.
    m_hover.sceneSettled();
    wlr_seat* seat = m_session.seat.seat();
    if (output == nullptr
        || !m_image.visible()
        || m_tabletTools.near()
        || m_targets.outputs.at(wlr()->x, wlr()->y) != output) {
      return;
    }
    if (seat->drag != nullptr) {
      refreshDragContents();
      return;
    }
    if (m_grab.isDraggingIntoLayout()) {
      // The compositor owns drop targeting during a window move; client pointer focus stays suspended.
      m_dragEdgeScroll.update();
      m_grab.updateDropTarget();
      return;
    }
    // A held button keeps an implicit grab in the coordinate space of its press.
    if (!m_grab.isPassthrough() || seat->pointer_state.button_count != 0) {
      return;
    }
    // Content still in motion would flicker hover state on every frame. The next press resolves it regardless.
    if (!m_session.state.hidden()
        && (m_targets.desktop.overview.active() || m_scene.clock.activeFor(output) || m_gestures.movingContent())) {
      return;
    }

    // A frame where only the cursor moved finds the scene as the motion left it, with nothing new under the pointer.
    const SurfaceHit* known = m_lastHit.current(m_lastHit.last(), wlr()->x, wlr()->y);
    const SurfaceHit hit = known != nullptr ? *known : m_targets.hitTest.viewAt(wlr()->x, wlr()->y);
    if (known == nullptr) {
      m_lastHit.remember(wlr()->x, wlr()->y, hit);
    }
    m_targets.focus.notePointerHover(hit.view);
    if (!m_focus.stale(hit)) {
      return;
    }
    if (hit.surface != nullptr) {
      m_focus.set(hit, monotonicMsec());
    } else {
      m_image.setDefault();
      m_focus.clear();
    }
    wlr_seat_pointer_notify_frame(seat);
    m_constraints.update(hit.surface);
    updateInteractiveCursor(hit.view);
  }

  void Cursor::showResizeCursor(uint32_t edges) {
    const char* name = wlr_xcursor_get_resize_name(static_cast<enum wlr_edges>(edges));
    m_image.setOverride(name != nullptr ? name : "default");
  }

  void Cursor::updateInteractiveCursor(View* under, const std::optional<SsdFrameHit>* frameHit) {
    if (m_session.state.hidden()) {
      m_image.setOverride(nullptr);
      return;
    }
    // The overview owns the cursor ahead of desktop resize and hover hints (pinned by overview/card_close_button).
    if (const Overview& overview = m_targets.desktop.overview; overview.active()) {
      m_image.setOverride(overview.desiredCursor());
      return;
    }

    if (m_grab.resizesAroundCenter()) {
      m_image.setOverride("all-scroll");
      return;
    }
    if (const uint32_t edges = m_grab.resizeEdges(); edges != 0) {
      showResizeCursor(edges);
      return;
    }
    if (m_grab.isMove()) {
      if (m_targets.hold.moves(m_grab.grabbedView())) {
        m_image.setOverride("grabbing");
      }
      return;
    }

    // Hover hints the edges a resize drag will take; a move shows its cursor once the drag starts.
    if (under != nullptr && under->mapped() && resizeDragReady(m_path.bindings)) {
      // Mod+right on an attached utility resizes the window it belongs to.
      View* resized = under->attachment().utility() ? under->attachment().root() : under;
      if (const uint32_t edges = resizeEdgesAt(resized, wlr()->x, wlr()->y); edges != 0) {
        showResizeCursor(edges);
        return;
      }
    }

    if (!windowDragFor(m_path.bindings, BTN_LEFT)) {
      if (const auto hit = frameHit != nullptr ? *frameHit : m_targets.hitTest.ssdFrameAt(wlr()->x, wlr()->y)) {
        if (hit->part == SsdFramePart::Resize) {
          showResizeCursor(hit->edges);
        } else {
          m_image.setOverride(FrameControls::actsOnClick(*hit->view, hit->part) ? "pointer" : "default");
        }
        return;
      }
      if (const auto hit = tiledEdge()) {
        showResizeCursor(hit->edges);
        return;
      }
    }
    m_image.setOverride(nullptr);
  }

  void Cursor::refreshInteractiveCursor() {
    if (m_session.state.stopping() || m_path.selection.selecting()) {
      return;
    }
    updateInteractiveCursor(
        m_grab.isPassthrough() ? m_targets.hitTest.viewAt(wlr()->x, wlr()->y).view : m_grab.grabbedView()
    );
  }

#ifdef UMBRIEL_HARNESS
  std::optional<Cursor::RenderedCursorStateForTest> Cursor::renderedCursorStateForTest() const {
    wlr_output* output = wlr_output_layout_output_at(m_targets.outputs.layout(), wlr()->x, wlr()->y);
    if (output == nullptr) {
      return std::nullopt;
    }

    wlr_output_cursor* outputCursor = nullptr;
    wl_list_for_each(outputCursor, &output->cursors, link) {
      if (outputCursor->enabled && outputCursor->visible && outputCursor->texture != nullptr) {
        return RenderedCursorStateForTest{
            .textureWidth = outputCursor->texture->width,
            .textureHeight = outputCursor->texture->height,
            .renderWidth = outputCursor->width,
            .renderHeight = outputCursor->height,
        };
      }
    }
    return std::nullopt;
  }
#endif

} // namespace umbriel
