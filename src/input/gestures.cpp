#include "input/gestures.h"

#include "config/config.h"
#include "core/event_time.h"
#include "core/gesture_physics.h"
#include "core/seat_focus.h"
#include "core/session_state.h"
#include "focus/focus_manager.h"
#include "input/bindings.h"
#include "input/cursor.h"
#include "input/input_activity.h"
#include "layout/scrolling.h"
#include "output/output.h"
#include "output/output_zoom.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/screenshot_selection.h"
#include "view/view.h"
// clang-format off
#include <algorithm>
#include <cmath>
#include "wlr.h"
// clang-format on
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <utility>

namespace umbriel {

  namespace {
    // Finger travel for a full overview open or close. One workspace of the three-finger switch travels the same
    // distance, so the hand reads one gesture distance on either side of the overview.
    constexpr double kOverviewDistancePx = 300.0;
    // Scale change from the pinch start (1.0) for a full overview open or close.
    constexpr double kPinchOverviewSpan = 0.25;

    int touchpadGestureDirection(wlr_pointer* pointer) {
      if (pointer == nullptr || !wlr_input_device_is_libinput(&pointer->base)) {
        return 1;
      }
      libinput_device* device = wlr_libinput_get_device_handle(&pointer->base);
      if (device == nullptr || libinput_device_config_scroll_has_natural_scroll(device) == 0) {
        return 1;
      }
      return libinput_device_config_scroll_get_natural_scroll_enabled(device) != 0 ? 1 : -1;
    }

  } // namespace

  void Gestures::onSwipeBegin(wl_listener* listener, void* data) {
    Gestures* self;
    self = wl_container_of(listener, self, m_swipeBegin);
    self->handleSwipeBegin(data);
  }
  void Gestures::onSwipeUpdate(wl_listener* listener, void* data) {
    Gestures* self;
    self = wl_container_of(listener, self, m_swipeUpdate);
    self->handleSwipeUpdate(data);
  }
  void Gestures::onSwipeEnd(wl_listener* listener, void* data) {
    Gestures* self;
    self = wl_container_of(listener, self, m_swipeEnd);
    self->handleSwipeEnd(data);
  }
  void Gestures::onPinchBegin(wl_listener* listener, void* data) {
    Gestures* self;
    self = wl_container_of(listener, self, m_pinchBegin);
    self->handlePinchBegin(data);
  }
  void Gestures::onPinchUpdate(wl_listener* listener, void* data) {
    Gestures* self;
    self = wl_container_of(listener, self, m_pinchUpdate);
    self->handlePinchUpdate(data);
  }
  void Gestures::onPinchEnd(wl_listener* listener, void* data) {
    Gestures* self;
    self = wl_container_of(listener, self, m_pinchEnd);
    self->handlePinchEnd(data);
  }
  void Gestures::onHoldBegin(wl_listener* listener, void* data) {
    Gestures* self;
    self = wl_container_of(listener, self, m_holdBegin);
    self->handleHoldBegin(data);
  }
  void Gestures::onHoldEnd(wl_listener* listener, void* data) {
    Gestures* self;
    self = wl_container_of(listener, self, m_holdEnd);
    self->handleHoldEnd(data);
  }

  Gestures::Gestures(Cursor& cursor, SessionContext session, InputTargets targets, InputPath path)
      : m_cursor(cursor), m_session(session), m_targets(targets), m_path(path), m_client(session.seat.seat()) {
    auto& events = cursor.wlr()->events;

    m_swipeBegin.notify = onSwipeBegin;
    wl_signal_add(&events.swipe_begin, &m_swipeBegin);
    m_swipeUpdate.notify = onSwipeUpdate;
    wl_signal_add(&events.swipe_update, &m_swipeUpdate);
    m_swipeEnd.notify = onSwipeEnd;
    wl_signal_add(&events.swipe_end, &m_swipeEnd);
    m_pinchBegin.notify = onPinchBegin;
    wl_signal_add(&events.pinch_begin, &m_pinchBegin);
    m_pinchUpdate.notify = onPinchUpdate;
    wl_signal_add(&events.pinch_update, &m_pinchUpdate);
    m_pinchEnd.notify = onPinchEnd;
    wl_signal_add(&events.pinch_end, &m_pinchEnd);
    m_holdBegin.notify = onHoldBegin;
    wl_signal_add(&events.hold_begin, &m_holdBegin);
    m_holdEnd.notify = onHoldEnd;
    wl_signal_add(&events.hold_end, &m_holdEnd);
  }

  Gestures::~Gestures() {
    wl_list_remove(&m_swipeBegin.link);
    wl_list_remove(&m_swipeUpdate.link);
    wl_list_remove(&m_swipeEnd.link);
    wl_list_remove(&m_pinchBegin.link);
    wl_list_remove(&m_pinchUpdate.link);
    wl_list_remove(&m_pinchEnd.link);
    wl_list_remove(&m_holdBegin.link);
    wl_list_remove(&m_holdEnd.link);
  }

  void Gestures::cancelForOutput(DesktopOutput* output) {
    if (m_pinchOutput == output) {
      m_pinchOutput = nullptr;
    }
    if (m_output == output
        && (m_state == State::Pending
            || m_state == State::Scroll
            || m_state == State::Switch
            || m_state == State::OverviewSelect)) {
      // Hard reset: do NOT call into workspace/group objects (they may be mid-destruction).
      m_output = nullptr;
      m_scrollWorkspace = nullptr;
      m_switchGroup = nullptr;
      m_scrollSource = ScrollSource::None;
      m_state = State::Idle;
    }
  }

  void Gestures::cancelForLayoutChange() {
    if (m_state == State::Idle || m_state == State::Forward) {
      return;
    }
    // The old layout objects are still installed here, so the settling paths in
    // cancelActive() can restore them before they are replaced.
    cancelActive();
    m_output = nullptr;
    m_scrollWorkspace = nullptr;
    m_switchGroup = nullptr;
    m_scrollSource = ScrollSource::None;
    m_state = State::Idle;
  }

  SwipePick Gestures::pickSwitchForOverview() {
    if (m_state != State::Switch) {
      return {};
    }
    WorkspaceGroup* group = m_switchGroup;
    Workspace* base = group != nullptr && group->slide().active() ? group->active() : nullptr;
    // Read the release before clearing the state: the filmstrip picks the swipe up from where the fingers left it, and
    // the projection is what decides which row that is.
    const GesturePhysics::StepRelease settle =
        base != nullptr ? switchSettle(monotonicMsec()) : GesturePhysics::StepRelease{};
    m_switchGroup = nullptr;
    m_output = nullptr;
    m_state = State::Idle;
    if (base == nullptr) {
      return {};
    }
    int delta = settle.target;
    Workspace* target = base;
    if (delta < 0 && group->slide().previous() != nullptr) {
      target = group->slide().previous();
    } else if (delta > 0 && group->slide().next() != nullptr) {
      target = group->slide().next();
    } else {
      delta = 0;
    }
    return {
        .group = group,
        .target = target,
        .offset = settle.position - delta,
        .velocity = settle.velocity,
    };
  }

  void Gestures::cancelActive() {
    m_client.cancel();
    switch (m_state) {
    case State::Scroll:
      finishScroll(true, 0);
      break;
    case State::Switch:
      finishSwitch(true, 0);
      break;
    case State::Overview:
      finishOverview(true, 0);
      break;
    case State::OverviewSelect:
      m_targets.desktop.overview.navigation().end(true, 0, NavigationSource::Swipe);
      m_state = State::Idle;
      break;
    case State::Forward:
    case State::Pending:
    case State::Idle:
      m_state = State::Idle;
      break;
    }
  }

  bool Gestures::beginScroll(Workspace* workspace, double scale, ScrollSource source) {
    ScrollingLayout* scrolling = workspace != nullptr ? workspace->scrollingLayout() : nullptr;
    if (scrolling == nullptr || scrolling->columns().empty()) {
      return false;
    }
    m_scrollWorkspace = workspace;
    m_viewportPrimary = workspace->scrollViewportExtent();
    m_scrollStart = scrolling->scroll();
    const auto bounds = scrolling->scrollBounds(m_viewportPrimary);
    m_scrollLow = bounds[0];
    m_scrollHigh = bounds[1];
    m_scrollTracker.reset();
    m_scrollStartCentered = scrolling->centeredRest();
    m_scrollScale = scale;
    m_scrollVertical = workspace->scrollingVertical();
    m_scrollSource = source;
    workspace->markArrange(false);
    m_state = State::Scroll;
    return true;
  }

  void Gestures::updateScroll(double delta, uint32_t timeMsec) {
    if (m_state != State::Scroll || m_scrollWorkspace == nullptr) {
      return;
    }
    WorkspaceGroup* group = m_output != nullptr ? m_targets.desktop.workspaces.groupOn(m_output) : nullptr;
    const bool overviewPointer = m_scrollSource == ScrollSource::OverviewPointer;
    if (group == nullptr || (!overviewPointer && group->active() != m_scrollWorkspace)) {
      finishScroll(true, timeMsec);
      return;
    }
    ScrollingLayout* scrolling = m_scrollWorkspace->scrollingLayout();
    if (scrolling == nullptr) {
      finishScroll(true, timeMsec);
      return;
    }
    m_scrollTracker.push(delta, timeMsec);
    // Damp travel past either strip end: with no column to scroll to there is only the spring-back, and following the
    // fingers one-to-one makes that snap look violent.
    const double limit = GesturePhysics::kOverscrollLimit * std::max(1, m_viewportPrimary);
    const double raw = m_scrollStart - m_scrollTracker.pos() * m_scrollScale;
    scrolling->setInteractiveScroll(GesturePhysics::rubberBand(raw, m_scrollLow, m_scrollHigh, limit));
    m_scrollWorkspace->markArrange(false);
  }

  void Gestures::updateSwitch(double travel, uint32_t timeMsec) {
    if (m_state != State::Switch || m_switchGroup == nullptr) {
      return;
    }
    // Natural: swiping toward the negative axis direction moves to the next workspace.
    m_switchTracker.push(-travel * m_naturalScrollDirection, timeMsec);
    const double lo = m_hasPrev ? -1.0 : 0.0;
    const double hi = m_hasNext ? 1.0 : 0.0;
    const double position = GesturePhysics::rubberBand(
        m_switchStart + m_switchTracker.pos() / kSwipeWorkspacePx, lo, hi, GesturePhysics::kOverscrollLimit
    );
    m_switchGroup->slide().apply(position);
  }

  GesturePhysics::StepRelease Gestures::switchSettle(uint32_t timeMsec) {
    // Idle time between the last motion event and the release still bleeds speed, so feed a zero-delta sample before
    // reading the tracker. The strip scroll does the same for the same reason.
    m_switchTracker.push(0.0, timeMsec);
    return GesturePhysics::release(
        m_switchTracker, kSwipeWorkspacePx, m_switchStart, m_hasPrev ? -1.0 : 0.0, m_hasNext ? 1.0 : 0.0
    );
  }

  bool Gestures::beginPointerScroll(double lx, double ly) {
    if (m_session.state.hidden() || m_path.selection.selecting()) {
      return false;
    }
    if (m_state != State::Idle) {
      cancelActive();
    }
    if (Overview& overview = m_targets.desktop.overview; overview.active()) {
      // The row under the pointer, not the active one: the overview pans whichever row the drag started over, and the
      // strip it scrolls always runs across the workspace axis.
      Workspace* workspace = overview.pointerScrollWorkspace(lx, ly);
      WorkspaceGroup* group = workspace != nullptr ? workspace->group() : nullptr;
      m_output = group != nullptr ? group->output() : nullptr;
      // Previews are drawn at the settled zoom, so travel over one covers that much more of the content below it.
      if (m_output == nullptr
          || !beginScroll(workspace, 1.0 / OverviewZoom::settled(), ScrollSource::OverviewPointer)) {
        m_output = nullptr;
        return false;
      }
      return true;
    }
    DesktopOutput* output = m_targets.outputs.preferred();
    WorkspaceGroup* group = output != nullptr ? m_targets.desktop.workspaces.groupOn(output) : nullptr;
    return beginPointerScroll(group != nullptr ? group->active() : nullptr);
  }

  bool Gestures::beginPointerScroll(Workspace* workspace) {
    if (m_session.state.hidden()) {
      return false;
    }
    if (m_state != State::Idle) {
      cancelActive();
    }
    // updateScroll() cancels once the strip is no longer its output's active workspace, so require that up front.
    WorkspaceGroup* group = workspace != nullptr ? workspace->group() : nullptr;
    m_output = group != nullptr && group->active() == workspace ? group->output() : nullptr;
    if (m_output == nullptr || !beginScroll(workspace, 1.0, ScrollSource::Pointer)) {
      m_output = nullptr;
      return false;
    }
    return true;
  }

  void Gestures::updatePointerScroll(double dx, double dy, uint32_t timeMsec) {
    if (pointerScrollActive()) {
      updateScroll(m_scrollVertical ? dy : dx, timeMsec);
    }
  }

  void Gestures::endPointerScroll(bool cancelled, uint32_t timeMsec) {
    if (pointerScrollActive()) {
      finishScroll(cancelled, timeMsec);
    }
  }

  // ===== Swipe handlers =====

  void Gestures::handleSwipeBegin(void* data) {
    auto* event = static_cast<wlr_pointer_swipe_begin_event*>(data);
    m_path.activity.noteStarted();
    m_path.bindings.cancelModifierTap();
    if (m_session.state.hidden() || m_path.selection.selecting()) {
      return;
    }
    if (pointerScrollActive()) {
      return;
    }
    if (m_state != State::Idle) {
      cancelActive();
    }
    const SwipeSlots* slots = swipeSlots(config().input.touchpad.gestures, event->fingers);
    if (slots != nullptr && !forwardsSwipe(*slots)) {
      // The direction decides what the swipe drives, so wait for enough travel to tell it.
      m_naturalScrollDirection = touchpadGestureDirection(event->pointer);
      m_fingers = event->fingers;
      m_state = State::Pending;
      m_accumX = 0;
      m_accumY = 0;
      m_output = nullptr;
      return;
    }
    m_state = State::Forward;
    m_client.beginSwipe(event->time_msec, event->fingers);
  }

  void Gestures::handleSwipeUpdate(void* data) {
    auto* event = static_cast<wlr_pointer_swipe_update_event*>(data);
    m_path.activity.noteStarted();
    if (m_session.state.hidden() || m_path.selection.selecting()) {
      return;
    }
    if (pointerScrollActive()) {
      return;
    }

    switch (m_state) {
    case State::Forward:
      m_client.updateSwipe(event->time_msec, event->dx, event->dy);
      return;

    case State::Pending: {
      m_accumX += event->dx;
      m_accumY += event->dy;
      const double maxAccum = std::max(std::abs(m_accumX), std::abs(m_accumY));
      if (maxAccum < GesturePhysics::kAxisLock) {
        return; // Not enough travel to decide axis.
      }
      const SwipeSlots& slots = *swipeSlots(config().input.touchpad.gestures, m_fingers);
      const SwipeDirection direction = swipeDirection(m_accumX, m_accumY);
      Overview& overview = m_targets.desktop.overview;
      if (overview.active()) {
        if (overview.cardDrag().active()) {
          m_state = State::Idle;
          return;
        }
        if (const auto raise = openOverviewDirection(slots, direction, overview.spread())) {
          beginOverviewGesture(*raise, false, event->time_msec);
        } else if (swipeAction(slots, direction) == SwipeAction::Workspaces) {
          const wlr_cursor* cursor = m_cursor.wlr();
          overview.navigation().begin(event->pointer, NavigationSource::Swipe, cursor->x, cursor->y);
          m_state = State::OverviewSelect;
          // Navigation has seen no travel yet: hand it what decided the direction, as it read every delta before.
          overview.navigation().update(
              -m_accumX * m_naturalScrollDirection, -m_accumY * m_naturalScrollDirection, event->time_msec
          );
        } else {
          m_state = State::Idle;
        }
        return;
      }
      switch (swipeAction(slots, direction)) {
      case SwipeAction::None:
        m_state = State::Idle;
        return;
      case SwipeAction::Overview:
      case SwipeAction::OverviewSpread:
        beginOverviewGesture(direction, swipeAction(slots, direction) == SwipeAction::OverviewSpread, event->time_msec);
        return;
      case SwipeAction::Workspaces:
        break;
      }
      wlr_output* wlrOut = m_targets.outputs.preferredWlr();
      DesktopOutput* out = DesktopOutput::from(wlrOut);
      if (out == nullptr || m_targets.desktop.workspaces.groupOn(out) == nullptr) {
        m_state = State::Idle;
        return;
      }
      m_output = out;
      m_workspaceAxis = m_targets.desktop.workspaces.groupOn(out)->workspaceAxis();
      // Ties resolve to the vertical component, as they always have.
      const bool horizontalTravel = std::abs(m_accumX) > std::abs(m_accumY);
      const bool alongWorkspaceAxis = horizontalTravel == (m_workspaceAxis == WorkspaceAxis::Horizontal);

      if (!alongWorkspaceAxis) {
        // Perpendicular to the workspace axis is the strip axis: scroll it.
        Workspace* ws = m_targets.desktop.workspaces.groupOn(out)->active();
        ScrollingLayout* scrolling = ws != nullptr ? ws->scrollingLayout() : nullptr;
        if (scrolling == nullptr || scrolling->columns().empty()) {
          m_state = State::Idle;
          return;
        }
        const double scale =
            static_cast<double>(ws->scrollViewportExtent()) / kSwipeViewportPx * m_naturalScrollDirection;
        if (!beginScroll(ws, scale, ScrollSource::Swipe)) {
          m_state = State::Idle;
        }
      } else {
        // Travel along the workspace axis switches workspaces.
        WorkspaceGroup* group = m_targets.desktop.workspaces.groupOn(out);
        if (!group->slide().begin(true, true, config().workspaces.skipEmpty)) {
          m_state = State::Idle;
          return;
        }
        m_hasPrev = group->slide().previous() != nullptr;
        m_hasNext = group->slide().next() != nullptr;
        m_switchGroup = group;
        m_switchTracker.reset();
        m_switchStart = group->slide().progress();
        m_state = State::Switch;
        // The travel that decided the axis is this gesture's first reading, so the slide moves with the fingers from
        // the frame the lock happens instead of after it.
        updateSwitch(m_workspaceAxis == WorkspaceAxis::Horizontal ? event->dx : event->dy, event->time_msec);
      }
      return;
    }

    case State::Scroll: {
      // Natural: fingers move against the strip axis → content follows them. Past either edge the strip is
      // rubber-banded rather than clamped; the release resolves the overscroll.
      updateScroll(m_scrollVertical ? event->dy : event->dx, event->time_msec);
      return;
    }

    case State::Switch: {
      // slideApply needs a live slide. Another workspace change (a switch, a reorder) can settle it under the fingers.
      DesktopOutput* out = m_targets.outputs.preferred();
      if (out == nullptr
          || m_targets.desktop.workspaces.groupOn(out) != m_switchGroup
          || !m_switchGroup->slide().active()) {
        m_switchGroup->slide().finish();
        m_switchGroup = nullptr;
        m_output = nullptr;
        m_state = State::Idle;
        return;
      }
      updateSwitch(m_workspaceAxis == WorkspaceAxis::Horizontal ? event->dx : event->dy, event->time_msec);
      return;
    }

    case State::OverviewSelect: {
      Overview& overview = m_targets.desktop.overview;
      if (overview.cardDrag().active()) {
        m_state = State::Idle;
        return;
      }
      if (!overview.interactive()) {
        // The overview started closing under the fingers; the rest of this swipe belongs to nothing.
        overview.navigation().cancel();
        m_state = State::Idle;
        return;
      }
      overview.navigation().update(
          -event->dx * m_naturalScrollDirection, -event->dy * m_naturalScrollDirection, event->time_msec
      );
      return;
    }

    case State::Overview:
      updateOverview(travelAlong(m_overviewDirection, event->dx, event->dy), event->time_msec);
      return;

    case State::Idle:
      return;
    }
  }

  void Gestures::handleSwipeEnd(void* data) {
    auto* event = static_cast<wlr_pointer_swipe_end_event*>(data);
    m_path.activity.noteContinued();

    if (m_session.state.hidden() || m_path.selection.selecting()) {
      return;
    }
    if (pointerScrollActive()) {
      return;
    }

    switch (m_state) {
    case State::Forward:
      m_client.endSwipe(event->time_msec, event->cancelled);
      m_state = State::Idle;
      return;

    case State::Pending:
      m_state = State::Idle;
      return;
    case State::OverviewSelect:
      m_targets.desktop.overview.navigation().end(event->cancelled, event->time_msec, NavigationSource::Swipe);
      m_state = State::Idle;
      return;

    case State::Scroll:
      finishScroll(event->cancelled, event->time_msec);
      return;

    case State::Switch:
      finishSwitch(event->cancelled, event->time_msec);
      return;

    case State::Overview:
      finishOverview(event->cancelled, event->time_msec);
      return;

    case State::Idle:
      return;
    }
  }

  // ===== Overview gesture =====

  void Gestures::beginOverviewGesture(SwipeDirection direction, bool spread, uint32_t timeMsec) {
    Overview& overview = m_targets.desktop.overview;
    overview.navigation().cancel();
    m_state = State::Overview;
    m_overviewWasOpen = overview.active();
    m_overviewDirection = direction;
    m_overviewSpread = spread;
    m_overviewTracker.reset();
    // The travel that decided the direction is the first reading, so the overview follows the fingers from the start.
    updateOverview(travelAlong(direction, m_accumX, m_accumY), timeMsec);
  }

  void Gestures::updateOverview(double travel, uint32_t timeMsec) {
    // Travel along the direction opens, against it closes; base is where the gesture started.
    const double base = m_overviewWasOpen ? 1.0 : 0.0;
    m_overviewTracker.push(travel, timeMsec);
    const double p = GesturePhysics::rubberBand(
        base + m_overviewTracker.pos() / kOverviewDistancePx, 0.0, 1.0, GesturePhysics::kOverscrollLimit
    );
    m_targets.desktop.overview.gestureUpdate(p, m_overviewSpread);
  }

  // ===== Overview finish =====

  void Gestures::finishOverview(bool cancelled, uint32_t timeMsec) {
    m_state = State::Idle;
    const double base = m_overviewWasOpen ? 1.0 : 0.0;
    bool commitOpen = m_overviewWasOpen;
    double velocity = 0.0;
    if (!cancelled) {
      m_overviewTracker.push(0.0, timeMsec);
      const GesturePhysics::StepRelease release =
          GesturePhysics::release(m_overviewTracker, kOverviewDistancePx, base, 0.0, 1.0);
      commitOpen = release.target == 1;
      velocity = release.velocity;
    }
    m_targets.desktop.overview.gestureEnd(commitOpen, velocity);
  }

  // ===== Scroll finish =====

  void Gestures::finishScroll(bool cancelled, uint32_t timeMsec) {
    Workspace* workspace = m_scrollWorkspace;
    DesktopOutput* output = m_output;
    m_state = State::Idle;
    m_scrollSource = ScrollSource::None;
    m_scrollWorkspace = nullptr;
    m_output = nullptr;
    if (workspace == nullptr) {
      return;
    }
    ScrollingLayout* scrolling = workspace->scrollingLayout();
    if (scrolling == nullptr) {
      return;
    }
    WorkspaceGroup* group = output != nullptr ? m_targets.desktop.workspaces.groupOn(output) : nullptr;
    if (group == nullptr || group->active() != workspace) {
      cancelled = true;
    }
    if (cancelled) {
      scrolling->setScroll(m_scrollStart, m_scrollStartCentered);
      workspace->markArrange(true);
      return;
    }

    // Idle time between the last motion event and the release still bleeds speed, so feed a zero-delta sample before
    // reading the tracker.
    m_scrollTracker.push(0.0, timeMsec);

    const double currentScroll = scrolling->scroll();
    // Where the swipe would coast to a stop, damped the same way as the travel so a release past the strip end settles
    // on the end column instead of reading as a miss.
    const double limit = GesturePhysics::kOverscrollLimit * std::max(1, m_viewportPrimary);
    const double projected = GesturePhysics::rubberBand(
        m_scrollStart - m_scrollTracker.projectedEndPos() * m_scrollScale, m_scrollLow, m_scrollHigh, limit
    );

    const auto columnCount = static_cast<int>(scrolling->columns().size());

    // Snapping points are each column's resting offsets (ScrollingLayout::snapScrolls). Release settles on the point
    // closest to the projected position, so a flick commits whatever column it would decelerate past, not merely the
    // one under the fingers.
    int best = -1;
    double bestDist = 1e18;
    double bestSnap = currentScroll;
    for (int i = 0; i < columnCount; ++i) {
      for (const double snap : scrolling->snapScrolls(i, m_viewportPrimary)) {
        const double dist = std::abs(snap - projected);
        if (dist < bestDist) {
          bestDist = dist;
          bestSnap = snap;
          best = i;
        }
      }
    }

    // Focus the outermost column fully visible at the snap in the travel direction: wide viewports
    // show several columns, and the hand expects the farthest one it swiped toward.
    const bool forward = projected >= currentScroll;
    if (forward) {
      for (int i = best + 1; i < columnCount; ++i) {
        const auto x = static_cast<double>(scrolling->columnX(i, m_viewportPrimary));
        const auto w = static_cast<double>(scrolling->columnWidth(i, m_viewportPrimary));
        if (x < bestSnap || x + w > bestSnap + static_cast<double>(m_viewportPrimary)) {
          break;
        }
        best = i;
      }
    } else {
      for (int i = best - 1; i >= 0; --i) {
        const auto x = static_cast<double>(scrolling->columnX(i, m_viewportPrimary));
        const auto w = static_cast<double>(scrolling->columnWidth(i, m_viewportPrimary));
        if (x < bestSnap || x + w > bestSnap + static_cast<double>(m_viewportPrimary)) {
          break;
        }
        best = i;
      }
    }

    if (best < 0) {
      scrolling->settleScroll();
      workspace->ensureFocusedVisible();
      workspace->markArrange(true);
      return;
    }

    // Park the strip exactly on the chosen snap before selecting its column. Gesture focus keeps this placement instead
    // of revealing the column again from the overscrolled position; only the centering policy moves it from here.
    scrolling->setScroll(bestSnap);

    View* focused = workspace->focusedView();
    if (focused != nullptr && scrolling->columnOf(focused) == best) {
      // Settle on the column already focused: no side to derive, since focus lands where it started. The pair of the
      // last focus move is the one to judge, and a pair that fits keeps the snap.
      workspace->reevaluateFocusedColumn();
      workspace->markArrange(true);
    } else if (!scrolling->columns()[static_cast<size_t>(best)].views.empty()) {
      // A tab group is entered on the tab it shows, as a directional focus move enters it.
      View* target = columnEntry(scrolling->columns()[static_cast<size_t>(best)]);
      m_targets.focus.focusView(target, FocusReason::Gesture);
      // The swipe chose the column, so the centering policy says where it rests, as after a focus move.
      scrolling->activateColumn(best, m_viewportPrimary);
      workspace->markArrange(true);
    } else {
      workspace->ensureFocusedVisible();
      workspace->markArrange(true);
    }
  }

  // ===== Switch finish =====

  void Gestures::finishSwitch(bool cancelled, uint32_t timeMsec) {
    if (m_switchGroup == nullptr || !m_switchGroup->slide().active()) {
      m_switchGroup = nullptr;
      m_output = nullptr;
      m_state = State::Idle;
      return;
    }
    int delta = 0;
    double velocity = 0.0;
    if (!cancelled) {
      const GesturePhysics::StepRelease settle = switchSettle(timeMsec);
      delta = settle.target;
      velocity = settle.velocity;
    }
    m_switchGroup->slide().settle(delta, velocity);
    if (delta != 0) {
      m_cursor.constraints().clear();
      m_targets.focus.refocus(m_output);
      m_cursor.hover().refocusAfterSceneChange();
    }
    m_switchGroup = nullptr;
    m_output = nullptr;
    m_state = State::Idle;
  }

  // ===== Pinch handlers =====

  void Gestures::handlePinchBegin(void* data) {
    auto* event = static_cast<wlr_pointer_pinch_begin_event*>(data);
    m_path.activity.noteStarted();
    m_path.bindings.cancelModifierTap();
    if (m_session.state.hidden() || m_path.selection.selecting()) {
      return;
    }
    m_pinchAction = PinchAction::None;
    m_pinchOutput = nullptr;
    const SwipeSlots* slots = swipeSlots(config().input.touchpad.gestures, event->fingers);
    const PinchAction action = slots != nullptr ? slots->pinch : PinchAction::None;
    if (action == PinchAction::None) {
      m_client.beginPinch(event->time_msec, event->fingers);
      return;
    }
    m_pinchAction = action;
    if (action == PinchAction::Zoom) {
      m_pinchOutput = m_targets.outputs.preferred();
      m_pinchBase = m_pinchOutput != nullptr ? Output::from(m_pinchOutput)->zoom().target() : 1.0;
      m_pinchZoomExponent = slots->pinchMultiplier;
      return;
    }
    if (pointerScrollActive()) {
      return;
    }
    if (m_state != State::Idle) {
      cancelActive();
    }
    Overview& overview = m_targets.desktop.overview;
    if (overview.cardDrag().active()) {
      return;
    }
    overview.navigation().cancel();
    m_state = State::Overview;
    m_overviewWasOpen = overview.active();
    m_overviewSpread = action == PinchAction::OverviewSpread;
    m_overviewTracker.reset();
    m_pinchOverviewTravel = 0.0;
  }

  void Gestures::handlePinchUpdate(void* data) {
    auto* event = static_cast<wlr_pointer_pinch_update_event*>(data);
    m_path.activity.noteStarted();
    if (m_session.state.hidden() || m_path.selection.selecting()) {
      return;
    }
    if (m_pinchAction == PinchAction::Zoom) {
      if (m_pinchOutput != nullptr) {
        const wlr_cursor* cursor = m_cursor.wlr();
        Output::from(m_pinchOutput)
            ->zoom()
            .setZoom(m_pinchBase * std::pow(event->scale, m_pinchZoomExponent), cursor->x, cursor->y);
      }
      return;
    }
    if (m_pinchAction != PinchAction::None) {
      if (m_state == State::Overview) {
        // The event scale is absolute from the pinch start; updateOverview consumes travel increments.
        const double travel = (1.0 - event->scale) / kPinchOverviewSpan * kOverviewDistancePx;
        updateOverview(travel - m_pinchOverviewTravel, event->time_msec);
        m_pinchOverviewTravel = travel;
      }
      return;
    }
    m_client.updatePinch(
        event->time_msec, {.dx = event->dx, .dy = event->dy, .scale = event->scale, .rotation = event->rotation}
    );
  }

  void Gestures::handlePinchEnd(void* data) {
    auto* event = static_cast<wlr_pointer_pinch_end_event*>(data);
    m_path.activity.noteContinued();
    if (m_pinchAction != PinchAction::None) {
      const PinchAction action = std::exchange(m_pinchAction, PinchAction::None);
      m_pinchOutput = nullptr;
      if (action != PinchAction::Zoom && m_state == State::Overview) {
        finishOverview(event->cancelled, event->time_msec);
      }
      return;
    }
    if (m_session.state.hidden() || m_path.selection.selecting()) {
      return;
    }
    m_client.endPinch(event->time_msec, event->cancelled);
  }

  // ===== Holds always belong to the client =====

  void Gestures::handleHoldBegin(void* data) {
    auto* event = static_cast<wlr_pointer_hold_begin_event*>(data);
    m_path.activity.noteStarted();
    m_path.bindings.cancelModifierTap();
    if (m_session.state.hidden() || m_path.selection.selecting()) {
      return;
    }
    m_client.beginHold(event->time_msec, event->fingers);
  }

  void Gestures::handleHoldEnd(void* data) {
    auto* event = static_cast<wlr_pointer_hold_end_event*>(data);
    m_path.activity.noteContinued();
    if (m_session.state.hidden() || m_path.selection.selecting()) {
      return;
    }
    m_client.endHold(event->time_msec, event->cancelled);
  }

} // namespace umbriel
