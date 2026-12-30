#include "input/hover_focus.h"

#include "config/config.h"
#include "core/animation_clock.h"
#include "core/seat_focus.h"
#include "core/session_state.h"
#include "core/state_events.h"
#include "focus/focus_manager.h"
#include "focus/hit_test.h"
#include "input/cursor.h"
#include "input/gestures.h"
#include "layer/layer_surfaces.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <utility>

namespace umbriel {

  HoverFocus::HoverFocus(
      Cursor& cursor, SessionContext session, InputTargets targets, const AnimationClock& clock,
      const Gestures& gestures
  )
      : m_cursor(cursor), m_session(session), m_targets(targets), m_clock(clock), m_gestures(gestures) {}

  HoverFocus::~HoverFocus() {
    if (m_sceneIdle != nullptr) {
      wl_event_source_remove(m_sceneIdle);
    }
  }

  void HoverFocus::forgetView(const View* view) {
    if (m_view == view) {
      m_view = nullptr;
    }
  }

  void HoverFocus::crossOutput(bool allowFocusChange) {
    // Crossing outputs updates keyboard / foreign-toplevel focus so clients that follow the
    // focused screen match preferredOutput() / workspace-switch behavior.
    wlr_output* output = wlr_output_layout_output_at(m_targets.outputs.layout(), m_cursor.wlr()->x, m_cursor.wlr()->y);
    if (output == m_output) {
      return;
    }
    m_output = output;
    // `focused` in the workspaces payload is the active workspace of the cursor's output, so crossing heads changes
    // it even when no workspace activates: a switch to a workspace already active elsewhere only warps the cursor.
    m_session.events.changed(StateEvent::Workspaces);
    wlr_seat* seat = m_session.seat.seat();
    if (allowFocusChange
        && config().input.focus.followsMouseEnabled()
        && !wlr_seat_pointer_has_grab(seat)
        && !wlr_seat_keyboard_has_grab(seat)
        && !m_session.state.hidden()
        && m_targets.desktop.layers.exclusiveKeyboard() == nullptr) {
      m_targets.focus.refocusExplicit(DesktopOutput::from(output));
    }
  }

  SurfaceHit HoverFocus::follow(const SurfaceHit& pointed, const Motion& motion, SceneHit* hit) {
    View* view = pointed.view;
    wlr_seat* seat = m_session.seat.seat();
    // Hover must preserve a popup's seat grabs. Transferring keyboard focus would cancel the grab and dismiss it.
    // Leave explicit focus actions and outside clicks free to transfer focus through their normal paths.
    if (seat->drag != nullptr
        || wlr_seat_pointer_has_grab(seat)
        || wlr_seat_keyboard_has_grab(seat)
        || m_session.state.hidden()
        || pointed.layer != nullptr
        || view == nullptr
        || !view->mapped()) {
      return pointed;
    }
    const double x = m_cursor.wlr()->x;
    const double y = m_cursor.wlr()->y;
    const bool moved = motion.oldX != x || motion.oldY != y;
    Workspace* workspace = view->workspace();
    const bool scrollRefocus = workspace != nullptr && workspace->scrollHoverFocusDeferred();
    if (scrollRefocus) {
      // Keep the refresh through rapid scroll retargets and zero-distance synthetic motion, such as button release.
      if (workspace->arrangePending() || workspace->layoutMotionActive() || m_gestures.movingContent() || !moved) {
        return pointed;
      }
      workspace->resumeScrollHoverFocus();
    }
    const bool always = config().input.focus.followsMouse == FollowsMouse::Always;
    const bool layoutMoving = (workspace != nullptr && workspace->layoutMotionActive()) || m_gestures.movingContent();
    // Consume the invalidation only after every hover-focus eligibility gate. PointerHover never arms it, so layout
    // motion caused by this focus cannot turn into another focus on the next input event. Sloppy hover refreshes only
    // when the scene put another window under the pointer: focus given to a window elsewhere stays while the pointer
    // remains over the window it was already on. Always hover refocuses on any motion while the layout is at rest.
    const bool invalidated = std::exchange(m_invalidated, false);
    const View* lastHovered = std::exchange(m_view, view);
    const bool refocus = always ? !layoutMoving : (scrollRefocus || invalidated) && view != lastHovered;
    bool entered = refocus && !keepsFocus(*view, scrollRefocus);
    // Nothing changed the scene since `view` was found, so the old position only matters when the pointer moved.
    if (!entered && moved) {
      const SurfaceHit* old =
          motion.origin != nullptr ? m_cursor.lastHit().current(*motion.origin, motion.oldX, motion.oldY) : nullptr;
      entered = view != (old != nullptr ? old->view : m_targets.hitTest.viewAt(motion.oldX, motion.oldY).view);
    }
    if (!entered) {
      return pointed;
    }
    // Workspace focus is remembered independently from the seat. A pinned window that kept focus across a workspace
    // switch can own the seat while this view remains its workspace's remembered focus, so only seat-global activation
    // of the window that would take the keyboard (a dialog attached to this one) makes this handoff redundant.
    if (view->attachment().inputDelegate()->activation().activated()) {
      m_targets.focus.notePointerHover(view, true);
      return pointed;
    }
    m_targets.focus.focusView(view, FocusReason::PointerHover);
    // Scroll may have moved another surface under the cursor; refresh hit-test for
    // pointer notify only. Keyboard focus stays on the entered view until a real enter.
    const SceneHit refreshed = m_targets.hitTest.sceneHitAt(x, y);
    if (hit != nullptr) {
      *hit = refreshed;
    }
    const SurfaceHit landed = m_targets.hitTest.viewAt(refreshed);
    m_cursor.lastHit().remember(x, y, landed);
    m_targets.focus.notePointerHover(landed.view);
    return landed;
  }

  bool HoverFocus::keepsFocus(View& view, bool afterStripScroll) const {
    // Keyboard focus is an escape from rule confinement. While the pointer remains inside that window, hover must not
    // immediately focus it again. A real re-entry (or a click) can still focus it.
    if (m_cursor.constraints().ruleApplies(view)) {
      return true;
    }
    if (afterStripScroll) {
      return false;
    }
    // A transient can open while the pointer remains over its parent. Hover within that ancestor must leave the child
    // focused so the pointer can reach it; crossing back into the ancestor still transfers focus.
    const View* focused = View::fromSurface(m_session.seat.surface());
    if (focused == nullptr || focused->workspace() != view.workspace()) {
      return false;
    }
    const View* parent = focused->attachment().transientParent();
    for (int depth = 0; depth < 16 && parent != nullptr; ++depth, parent = parent->attachment().transientParent()) {
      if (parent == &view) {
        return true;
      }
    }
    return false;
  }

  void HoverFocus::refocusAfterSceneChange() {
    if (config().input.focus.followsMouse != FollowsMouse::Always) {
      return;
    }
    m_scenePending = true;
    sceneSettled();
  }

  void HoverFocus::sceneSettled() {
    if (!m_scenePending || m_sceneIdle != nullptr) {
      return;
    }
    m_sceneIdle = wl_event_loop_add_idle(wl_display_get_event_loop(m_session.seat.seat()->display), onSceneIdle, this);
  }

  void HoverFocus::onSceneIdle(void* data) {
    auto* self = static_cast<HoverFocus*>(data);
    self->m_sceneIdle = nullptr;
    self->applySceneRefocus();
  }

  void HoverFocus::applySceneRefocus() {
    const double x = m_cursor.wlr()->x;
    const double y = m_cursor.wlr()->y;
    const DesktopOutput* output = m_targets.outputs.at(x, y);
    if (!m_scenePending || config().input.focus.followsMouse != FollowsMouse::Always || output == nullptr) {
      m_scenePending = false;
      return;
    }
    // Content still moving keeps the request: the frame that settles it schedules this again.
    if (m_clock.activeFor(output) || m_gestures.movingContent()) {
      return;
    }
    const SurfaceHit hit = m_targets.hitTest.viewAt(x, y);
    if (const Workspace* workspace = hit.view != nullptr ? hit.view->workspace() : nullptr;
        workspace != nullptr && (workspace->arrangePending() || workspace->layoutMotionActive())) {
      return;
    }
    m_scenePending = false;
    // The same gates as hover: grabs, lock, exclusive layers, and the overview keep their focus.
    if (!m_cursor.rests()
        || m_cursor.tabletTools().near()
        || hit.layer != nullptr
        || hit.view == nullptr
        || !hit.view->mapped()) {
      return;
    }
    m_view = hit.view;
    if (!hit.view->attachment().inputDelegate()->activation().activated() && !keepsFocus(*hit.view, false)) {
      m_targets.focus.focusView(hit.view, FocusReason::PointerScene);
    }
  }

} // namespace umbriel
