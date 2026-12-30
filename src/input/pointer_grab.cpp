#include "input/pointer_grab.h"

#include "config/config.h"
#include "core/event_time.h"
#include "core/seat_focus.h"
#include "core/session_state.h"
#include "input/cursor.h"
#include "input/tiled_edges.h"
#include "scene/scene_context.h"
#include "scene/scene_roots.h"
#include "view/pointer_hold.h"
#include "view/view.h"
#include "wlr.h"

#include <cmath>
#include <linux/input-event-codes.h>

namespace umbriel {

  PointerGrab::PointerGrab(
      Cursor& cursor, SessionContext session, const SceneContext& scene, InputTargets targets, Gestures& gestures
  )
      : m_cursor(cursor), m_session(session), m_targets(targets),
        m_hint(scene.clock, scene.roots.tree(SceneRoot::Drag)), m_move(*this, cursor, session, targets, m_hint),
        m_resize(cursor), m_pan(*cursor.wlr(), gestures) {}

  double PointerGrab::x() const { return m_cursor.wlr()->x; }
  double PointerGrab::y() const { return m_cursor.wlr()->y; }

  View* PointerGrab::grabbedView() const {
    switch (m_running) {
    case Operation::Move:
      return m_move.view();
    case Operation::Resize:
      return m_resize.view();
    case Operation::None:
    case Operation::Pan:
      return nullptr;
    }
    return nullptr;
  }

  void PointerGrab::publishHold() {
    switch (m_running) {
    case Operation::None:
      m_targets.hold.set({});
      return;
    case Operation::Move:
      m_targets.hold.set(m_move.hold());
      return;
    case Operation::Resize:
      m_targets.hold.set(m_resize.hold());
      return;
    case Operation::Pan:
      m_targets.hold.set({.kind = PointerHold::Kind::Pan});
      return;
    }
  }

  void PointerGrab::run(Operation operation, uint32_t button) {
    m_running = operation;
    m_button = button;
    publishHold();
  }

  bool PointerGrab::beginMove(View* view, uint32_t button, WindowMove::Options options) {
    if (view == nullptr || !view->mapped() || button == 0) {
      return false;
    }
    // An attached dialog's place is its parent's, so dragging it drags the window it lives in.
    view = view->attachment().root();
    if (!options.deferUntilThreshold && view->rules().resolved().blockMove.value_or(false)) {
      return false;
    }
    if (!isPassthrough()) {
      reset();
    }
    m_move.begin(*view, options);
    run(Operation::Move, button);
    m_move.present();
    m_cursor.refreshInteractiveCursor();
    return true;
  }

  bool PointerGrab::beginResize(View* view, uint32_t edges, uint32_t button, bool edgeDrag, FloatingResizeMode mode) {
    if (view == nullptr || !view->mapped() || button == 0) {
      return false;
    }
    if (!isPassthrough()) {
      reset();
    }
    const bool begun = m_resize.begin(*view, edges, edgeDrag, mode);
    if (begun) {
      run(Operation::Resize, button);
      m_resize.present();
    }
    m_cursor.refreshInteractiveCursor();
    return begun;
  }

  void PointerGrab::beginPendingResize(View* view, uint32_t edges, uint32_t button, bool edgeDrag) {
    m_resize.await(*view, edges, edgeDrag);
    run(Operation::Resize, button);
  }

  bool PointerGrab::beginScroll(uint32_t button, Workspace* workspace) {
    if (!m_pan.begin(workspace)) {
      return false;
    }
    // A pending title bar move hands its press over to the pan and ends as a click would.
    if (!isPassthrough()) {
      reset();
    }
    m_cursor.constraints().clear();
    m_pan.anchor();
    run(Operation::Pan, button);
    m_cursor.image().setOverride("grabbing");
    m_cursor.focus().clear();
    return true;
  }

  std::optional<uint32_t>
  PointerGrab::clientPointerGrabButton(const View* view, wlr_seat_client* seatClient, uint32_t serial) const {
    if (view == nullptr || !isPassthrough()) {
      return std::nullopt;
    }
    wlr_seat* seat = m_session.seat.seat();
    wlr_surface* focused = seat->pointer_state.focused_surface;
    if (seat->drag != nullptr
        || wlr_seat_pointer_has_grab(seat)
        || focused == nullptr
        || wlr_surface_get_root_surface(focused) != view->role().surface()
        || seat->pointer_state.button_count != 1) {
      return std::nullopt;
    }
    // X11 requests carry no seat client or serial; the pressed pointer on the window is their only credential.
    if (seatClient == nullptr) {
      return view->role().xwayland() ? std::optional(seat->pointer_state.grab_button) : std::nullopt;
    }
    if (seatClient->seat != seat || !wlr_seat_validate_pointer_grab_serial(seat, focused, serial)) {
      return std::nullopt;
    }
    return seat->pointer_state.grab_button;
  }

  void PointerGrab::beginClientMove(View* view, wlr_seat_client* seatClient, uint32_t serial) {
    const std::optional<uint32_t> button = clientPointerGrabButton(view, seatClient, serial);
    wlr_seat* seat = m_session.seat.seat();
    if (!button.has_value()
        || *button == 0
        || !m_clientPointerPress
        || m_clientPointerPress->button != *button
        || m_clientPointerPress->serial != seat->pointer_state.grab_serial
        || !beginMove(view, *button, {.deferUntilThreshold = true, .titleBar = true})) {
      return;
    }
    m_move.startFrom(m_clientPointerPress->x, m_clientPointerPress->y);
    // xdg-shell transfers this device away from the client for an accepted
    // interactive operation. The notify variant also retires wlroots' implicit
    // button grab; m_button keeps the raw release needed to finish ours.
    wlr_seat_pointer_notify_clear_focus(seat);
    // The client may already have crossed the threshold before requesting the move. Promote it now without another
    // motion event, keeping the current pointer grip instead of jumping back to the press position.
    m_cursor.replayMotion(monotonicMsec());
  }

  void PointerGrab::beginClientResize(View* view, wlr_seat_client* seatClient, uint32_t serial, uint32_t edges) {
    const std::optional<uint32_t> button = clientPointerGrabButton(view, seatClient, serial);
    if (!button.has_value() || *button == 0 || !beginResize(view, edges, *button)) {
      return;
    }
    wlr_seat_pointer_notify_clear_focus(m_session.seat.seat());
  }

  void PointerGrab::beginToplevelDrag(View* view, int x, int y, bool tileOnDrop) {
    if (!beginMove(view, m_session.seat.seat()->pointer_state.grab_button, {})) {
      return;
    }
    m_move.carryAlong(x, y, tileOnDrop);
    m_cursor.replayMotion(monotonicMsec());
  }

  void PointerGrab::finishToplevelDrag(bool place) {
    if (!isMove() || !m_move.carriedByClient()) {
      return;
    }
    if (place && !m_session.state.hidden()) {
      m_move.drop();
    } else {
      reset();
    }
  }

  void PointerGrab::promotePendingResize(double nextX, double nextY) {
    const auto awaited = m_running == Operation::Resize ? m_resize.awaited() : std::nullopt;
    if (!awaited) {
      return;
    }
    if (m_session.state.hidden()) {
      reset();
      return;
    }
    const bool center = awaited->edges == 0;
    // Without double-clicks to tell apart, a center press resizes on the first motion.
    const double slop =
        center && config().input.modRightDoubleClick == ModRightDoubleClick::None ? 0.0 : kDoubleClickSlop;
    if (std::abs(nextX - awaited->startX) <= slop && std::abs(nextY - awaited->startY) <= slop) {
      return;
    }
    if (center && !resizesFromCenter(awaited->view)) {
      reset();
      return;
    }
    // A drag is not a double-click's first press.
    m_lastModRightClick = {};
    beginResize(
        awaited->view, awaited->edges, m_button, awaited->edgeDrag,
        center ? FloatingResizeMode::Center : FloatingResizeMode::Edges
    );
  }

  bool PointerGrab::scrollMotion(uint32_t timeMsec) {
    if (m_running != Operation::Pan) {
      return false;
    }
    if (m_session.state.hidden()) {
      reset();
    } else {
      m_pan.motion(timeMsec);
    }
    return true;
  }

  bool PointerGrab::holdsBelowThreshold(uint32_t timeMsec) {
    if (!m_move.pending()) {
      return false;
    }
    if (!m_move.pastThreshold()) {
      return true;
    }
    // The tile's own strip pans even when the pointer has already crossed onto another output.
    if (const auto pan = m_move.titleBarPan(); pan && beginScroll(m_button, pan->workspace)) {
      // A pan is no click, so it must not arm a title bar double-click; lifting the window clears this for a move.
      m_lastTitleBarClick = {};
      // Apply the travel spent below the threshold so the strip catches up with the pointer.
      m_pan.catchUp(pan->dx, pan->dy, timeMsec);
      return true;
    }
    if (m_move.refuse()) {
      m_lastTitleBarClick = {};
      return true;
    }
    m_move.lift();
    return false;
  }

  bool PointerGrab::motion(uint32_t timeMsec) {
    if (isPassthrough()) {
      return false;
    }
    if (m_session.state.hidden()) {
      reset();
      return false;
    }
    if (isMove()) {
      if (holdsBelowThreshold(timeMsec)) {
        return true;
      }
      m_move.motion();
      m_cursor.dragEdgeScroll().update();
      // A toplevel drag moves a real window while wlroots keeps delivering
      // data-device enter and motion to the surfaces underneath it.
      return !m_move.carriedByClient();
    }
    if (m_running == Operation::Resize && !m_resize.motion()) {
      reset();
    }
    // Motion belongs to the grab, not to clients or focus-follows-mouse.
    return true;
  }

  bool PointerGrab::releaseScroll(uint32_t timeMsec, uint32_t button) {
    if (m_running != Operation::Pan) {
      return false;
    }
    if (button == m_button) {
      m_pan.end(m_session.state.hidden(), timeMsec);
      reset();
      // The grab cleared client focus on press and consumed every motion. Restore pointer delivery at the final
      // position without letting this synthetic pass override the column selected by the gesture.
      m_cursor.replayMotion(timeMsec);
    }
    return true;
  }

  bool PointerGrab::release() {
    switch (m_running) {
    case Operation::None:
    case Operation::Pan:
      return false;
    case Operation::Move:
      if (m_move.pending()) {
        reset();
      } else {
        m_move.drop();
      }
      return true;
    case Operation::Resize:
      m_resize.commit();
      reset();
      return true;
    }
    return false;
  }

  void PointerGrab::reset() {
    m_move.hidePreviews();
    m_cursor.dragEdgeScroll().cancel();
    View* view = grabbedView();
    if (m_running == Operation::Pan) {
      m_pan.end(true, 0);
    }
    m_move.end();
    m_resize.end();
    run(Operation::None, 0);
    m_move.restore();
    if (view != nullptr) {
      view->drag().closeReleaseWindow();
    }
    m_resize.restorePresentation();
    m_cursor.refreshInteractiveCursor();
  }

  void PointerGrab::toggleDragTarget(uint32_t button) {
    // The drag owns its initiating button, so the other main button is the one
    // free to retarget it.
    const uint32_t toggleButton = m_button == BTN_LEFT ? BTN_RIGHT : BTN_LEFT;
    if (button == toggleButton && isMove()) {
      m_move.toggleTarget();
    }
  }

  void PointerGrab::cancelStaleTiledResize() {
    if (m_running == Operation::Resize && m_resize.stale()) {
      reset();
    }
  }

  void PointerGrab::cancelLayoutInteraction() {
    // An axis change keeps the same layout object, so cancelStaleTiledResize()
    // cannot see it; the session's edges would still mean the old orientation.
    // A deferred resize press stores the same kind of press-time edges.
    if (m_running == Operation::Pan || (m_running == Operation::Resize && m_resize.dependsOnLayout())) {
      reset();
    }
  }

  void PointerGrab::updateDropTarget() {
    if (isMove()) {
      m_move.updateDropTarget();
    }
  }

  void PointerGrab::refreshDropZonePreview() { m_move.refreshDropZone(); }

  void PointerGrab::forgetView(const View* view) {
    if (m_lastTitleBarClick.view == view) {
      m_lastTitleBarClick = {};
    }
    if (m_lastModRightClick.view == view) {
      m_lastModRightClick = {};
    }
    // The dragged window itself keeps its place in the lifted group until handleUnmap's reset() puts the group back.
    m_move.forgetTab(view);
  }

  void PointerGrab::notePress(uint32_t button, uint32_t serial) {
    m_clientPointerPress = ClientPointerPress{.button = button, .serial = serial, .x = x(), .y = y()};
  }

  void PointerGrab::noteRelease(uint32_t button) {
    if (m_clientPointerPress && m_clientPointerPress->button == button) {
      m_clientPointerPress.reset();
    }
  }

  bool PointerGrab::titleBarClick(uint32_t timeMsec, View* view, bool pair) {
    if (pair && m_lastTitleBarClick.pairs(timeMsec, x(), y(), view)) {
      m_lastTitleBarClick = {};
      return true;
    }
    m_lastTitleBarClick = {timeMsec, x(), y(), view};
    return false;
  }

  bool PointerGrab::modRightClick(uint32_t timeMsec, View* view) {
    // Completing a pair clears the record so a third rapid click starts a fresh window. The slop is the square that
    // promotes the held press to a resize.
    if (m_lastModRightClick.view == view
        && timeMsec - m_lastModRightClick.timeMsec <= kDoubleClickMsec
        && std::abs(x() - m_lastModRightClick.x) <= kDoubleClickSlop
        && std::abs(y() - m_lastModRightClick.y) <= kDoubleClickSlop) {
      m_lastModRightClick = {};
      return true;
    }
    m_lastModRightClick = {timeMsec, x(), y(), view};
    return false;
  }

} // namespace umbriel
