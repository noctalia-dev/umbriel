#include "input/window_move.h"

#include "config/config.h"
#include "core/drag_threshold.h"
#include "core/seat_focus.h"
#include "core/session_state.h"
#include "focus/focus_manager.h"
#include "focus/hit_test.h"
#include "input/cursor.h"
#include "input/pointer_grab.h"
#include "layout/layout.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/hint_rect.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace umbriel {

  WindowMove::WindowMove(
      PointerGrab& grab, Cursor& cursor, SessionContext session, InputTargets targets, HintRect& hint
  )
      : m_grab(grab), m_cursor(cursor), m_session(session), m_targets(targets), m_hint(hint),
        m_zone(*cursor.wlr(), wl_display_get_event_loop(session.seat.seat()->display), targets.outputs, [this] {
          refreshDropZone();
        }) {}

  double WindowMove::x() const { return m_cursor.wlr()->x; }
  double WindowMove::y() const { return m_cursor.wlr()->y; }

  PointerHold::State WindowMove::hold() const {
    using Kind = PointerHold::Kind;
    if (!m_state) {
      return {};
    }
    return {
        .kind = m_state->toplevelDrag ? Kind::ToplevelDrag
            : m_state->pending        ? Kind::Press
                                      : Kind::Move,
        .view = m_state->view,
        .pending = m_state->pending,
    };
  }

  Workspace* WindowMove::destination(DesktopOutput* output) const {
    if (m_targets.desktop.scratchpads.contains(m_state->view)) {
      return m_state->view->workspace();
    }
    const WorkspaceGroup* group = m_targets.desktop.workspaces.groupOn(output);
    return group != nullptr ? group->active() : nullptr;
  }

  void WindowMove::begin(View& view, const Options& options) {
    const bool blocked = view.rules().resolved().blockMove.value_or(false);
    const bool tiled = view.placement().tiled();
    if (!tiled && !blocked && m_targets.desktop.scratchpads.contains(&view)) {
      view.maximize().restoreForMove();
    }
    const bool deferred =
        options.deferUntilThreshold || (!tiled && (view.region().current() || view.maximize().floatingMaximized()));
    m_cursor.constraints().clear();
    const bool pinned = !tiled && view.placement().pinned();
    // A pinned window is floating, but it remembers whether it was tiled when
    // it got pinned, and that is where unpinning it puts it back.
    const bool tiledUnderneath = tiled || (pinned && view.placement().restoresTiledOnUnpin());
    const wlr_fbox presented = view.motion().presentedBox();
    m_state = State{
        .view = &view,
        .offsetX = x() - presented.x,
        .offsetY = y() - presented.y,
        .target = tiled ? Target::Tiled : (pinned ? Target::Pinned : Target::Floating),
        .stackingLayout =
            !tiled && !pinned && view.workspace() != nullptr && view.workspace()->layoutMode() == LayoutMode::Stacking,
        .unpinned = tiledUnderneath ? Target::Tiled : Target::Floating,
        .sourceWorkspace = tiled ? view.workspace() : nullptr,
        .sourceWidth = std::nullopt,
        .sourceHeights = {},
        .drop = {},
        .preDragX = view.motion().targetX(),
        .preDragY = view.motion().targetY(),
        .preDragArea = view.floatingGeometry().usableArea(),
        .pending = tiled || deferred,
        .startX = x(),
        .startY = y(),
        .lastX = x(),
        .lastY = y(),
        .carryTabGroup = options.carryTabGroup,
        .tabGroup = {},
        .titleBar = options.titleBar,
        .moveBlocked = blocked,
    };
    if (Workspace* source = m_state->sourceWorkspace; source != nullptr) {
      m_state->sourceColumn = source->layout().columnOf(&view);
      m_state->sourceRow = source->layout().rowOf(&view);
      m_state->sourceWidth = captureDropColumnWidth(*source, &view);
      m_state->drop = {
          .workspace = source,
          .column = std::max(0, m_state->sourceColumn),
      };
    }
  }

  void WindowMove::present() {
    if (m_state->pending) {
      return;
    }
    m_state->view->drag().enter();
    m_state->physics = m_state->view->drag().beginPhysics(m_state->offsetX, m_state->offsetY);
  }

  void WindowMove::startFrom(double x, double y) {
    m_state->startX = x;
    m_state->startY = y;
  }

  void WindowMove::carryAlong(double offsetX, double offsetY, bool tileOnDrop) {
    m_state->toplevelDrag = true;
    m_grab.publishHold();
    m_state->offsetX = offsetX;
    m_state->offsetY = offsetY;
    if (tileOnDrop && !m_state->view->placement().pinned()) {
      m_state->target = Target::Tiled;
      m_state->sourceWorkspace = m_state->view->workspace();
    }
    if (m_state->pending) {
      lift();
    }
  }

  bool WindowMove::pastThreshold() const {
    const double dx = x() - m_state->startX;
    const double dy = y() - m_state->startY;
    return dx * dx + dy * dy >= kDragThreshold * kDragThreshold;
  }

  std::optional<WindowMove::TitleBarPan> WindowMove::titleBarPan() const {
    Workspace* workspace = m_state->view->workspace();
    if (!config().layout.scrolling.titleBarPan
        || !m_state->titleBar
        || m_state->target != Target::Tiled
        || workspace == nullptr
        || workspace->scrollingLayout() == nullptr) {
      return std::nullopt;
    }
    // The first motion past the threshold decides once: mostly along the strip pans it, anything else moves the window.
    const double dx = x() - m_state->startX;
    const double dy = y() - m_state->startY;
    const bool vertical = workspace->scrollingVertical();
    if (std::abs(vertical ? dy : dx) <= std::abs(vertical ? dx : dy)) {
      return std::nullopt;
    }
    return TitleBarPan{.workspace = workspace, .dx = dx, .dy = dy};
  }

  bool WindowMove::refuse() {
    if (!m_state->moveBlocked) {
      return false;
    }
    m_state->titleBar = false;
    return true;
  }

  void WindowMove::lift() {
    State& move = *m_state;
    View* view = move.view;
    bool restoredForMove = false;
    if (move.target == Target::Floating && (view->maximize().floatingMaximized() || view->region().current())) {
      restoredForMove = true;
      const int width = view->floatingSize().current()[0];
      const double fraction =
          width > 0 ? std::clamp((move.startX - view->motion().presentedBox().x) / width, 0.0, 1.0) : 0.5;
      view->maximize().restoreForMove();
      view->region().clear(false);
      move.preDragX = view->motion().targetX();
      move.preDragY = view->motion().targetY();
      const auto restored = view->floatingSize().current();
      move.offsetX = fraction * restored[0];
      const int h = view->chrome().titleBarHeight();
      if (h > 0) {
        move.offsetY = std::clamp(move.offsetY, -static_cast<double>(h), -1.0);
      }
      view->motion().setDragPosition(x() - move.offsetX, y() - move.offsetY, move.stackingLayout);
    }
    m_grab.forgetTitleBarClick();
    move.pending = false;
    m_grab.publishHold();
    if (move.sourceWorkspace != nullptr) {
      move.sourceHeights = captureColumnHeights(*move.sourceWorkspace, *view);
      if (move.carryTabGroup) {
        move.tabGroup = liftTabGroup(*move.sourceWorkspace, *view);
        if (!move.tabGroup.tabs.empty()) {
          move.sourceWidth = move.tabGroup.home.width;
        }
      }
      move.sourceWorkspace->layoutDetach(view, true);
    }
    view->drag().enter(restoredForMove);
    move.physics = view->drag().beginPhysics(move.offsetX, move.offsetY);
    move.lastX = x();
    move.lastY = y();
    m_cursor.refreshInteractiveCursor();
  }

  void WindowMove::motion() {
    follow();
    updateDropTarget();
    refreshDropZone();
  }

  void WindowMove::follow() {
    State& move = *m_state;
    View* view = move.view;
    view->motion().setDragPosition(
        static_cast<int>(x() - move.offsetX), static_cast<int>(y() - move.offsetY), move.stackingLayout
    );
    if (move.physics) {
      view->drag().move(x() - move.lastX, y() - move.lastY);
      move.lastX = x();
      move.lastY = y();
    }
    // A window dragged across a monitor boundary must span both outputs, not be
    // clipped to one. Native per-output rendering draws each half.
    view->setNodeEnabled(true);
    view->presentation().applyDrag();
  }

  void WindowMove::showHint(DesktopOutput* output, const wlr_box& box) {
    m_hint.show(output, box, config().appearance.cornerRadius);
    if (View* held = view(); m_targets.hold.moves(held)) {
      held->drag().setHintVisible(true);
    }
  }

  void WindowMove::hideHint() {
    m_hint.hideImmediate();
    if (View* held = view(); m_targets.hold.moves(held)) {
      held->drag().setHintVisible(false);
    }
  }

  void WindowMove::clearDropZone() {
    if (m_zone.clear()) {
      hideHint();
    }
  }

  void WindowMove::hidePreviews() {
    clearDropZone();
    hideHint();
  }

  void WindowMove::updateDropTarget() {
    // Only a drop back into the strip has a target to draw and choose.
    if (!landsInLayout()) {
      return;
    }
    DesktopOutput* output = m_targets.outputs.at(x(), y());
    const WorkspaceGroup* group = output != nullptr ? m_targets.desktop.workspaces.groupOn(output) : nullptr;
    if (group == nullptr || group->active() == nullptr || m_targets.hitTest.viewAt(x(), y()).layer != nullptr) {
      return;
    }
    Workspace* workspace = destination(output);
    if (workspace == nullptr) {
      return;
    }
    m_state->drop = computeDropTarget(
        *workspace, x(), y(), m_state->view,
        DropTargetOptions{
            .clipHintToUsable = true,
            .reserveScrollingViewportEdges = true,
            .endpointGapsOutsideColumns = false,
        }
    );
    if (m_state->drop.hintBox.width > 0 && m_state->drop.hintBox.height > 0) {
      showHint(output, m_state->drop.hintBox);
    } else {
      hideHint();
    }
    m_state->view->stacking().raise();
  }

  void WindowMove::refreshDropZone() {
    if (!m_state
        || m_state->pending
        || m_state->target != Target::Floating
        || m_state->toplevelDrag
        || m_session.seat.seat()->drag != nullptr) {
      clearDropZone();
      return;
    }
    DesktopOutput* output = m_targets.outputs.at(x(), y());
    if (output == nullptr || m_targets.desktop.workspaces.groupOn(output) == nullptr) {
      clearDropZone();
      return;
    }
    // The destination workspace decides, not the drag's saved source-layout flag.
    const Workspace* workspace = destination(output);
    if (workspace == nullptr
        || !workspace->layoutConfig().stacking.dropZones
        || !m_state->view->region().canSet(workspace)) {
      clearDropZone();
      return;
    }
    if (const auto& zone = m_zone.update(*m_state->view, *workspace, *output)) {
      showHint(zone->output, zone->box);
    } else {
      hideHint();
    }
  }

  void WindowMove::toggleTarget() {
    const WindowDragToggle toggle = config().input.windowDragToggle;
    // A `block_move` drag is never retargeted, and a scratchpad window has no layout to be dropped into.
    if (toggle == WindowDragToggle::None
        || !m_state->view->mapped()
        || m_state->moveBlocked
        || m_targets.desktop.scratchpads.contains(m_state->view)) {
      return;
    }
    if (m_state->pending) {
      lift();
    }

    clearDropZone();
    if (toggle == WindowDragToggle::Pinned) {
      m_state->target = m_state->target == Target::Pinned ? m_state->unpinned : Target::Pinned;
    } else {
      m_state->target = m_state->target == Target::Tiled ? Target::Floating : Target::Tiled;
    }

    if (m_state->target == Target::Tiled) {
      follow();
      updateDropTarget();
      return;
    }
    hideHint();
    retargetSize();
  }

  void WindowMove::retargetSize() {
    State& move = *m_state;
    View* view = move.view;
    const auto [width, height] = view->floatingSize().restoreSize();
    if (width > 0 && height > 0) {
      // Keep the pointer's grip on the window: it stays over the same fraction of
      // the window it grabbed, whatever the drop resizes it to.
      const int presentedWidth = view->presentation().size().width();
      const int presentedHeight = view->presentation().size().height();
      if (presentedWidth > 0 && presentedHeight > 0) {
        move.offsetX *= static_cast<double>(width) / presentedWidth;
        move.offsetY *= static_cast<double>(height) / presentedHeight;
      }
      view->floatingSize().request(width, height);
      view->presentation().beginResizeAnimation(width, height);
      if (move.physics) {
        view->drag().setGrab(move.offsetX, move.offsetY);
      }
    }
    follow();
  }

  void WindowMove::drop() {
    View* view = m_state->view;
    if (!view->mapped()) {
      m_grab.reset();
      return;
    }
    if (m_state->physics) {
      view->drag().endPhysics();
    }
    // Where the drag left the window. Read before the state change: becoming
    // floating re-places the window at its remembered origin, immediately when
    // position animations are off.
    const int dropX = view->motion().layoutX();
    const int dropY = view->motion().layoutY();
    // State first, placement second: a window that refused the drag's target
    // (a fullscreen window cannot be pinned) is still tiled here and drops back
    // into the layout rather than staying detached.
    const Workspace* workspace = destination(m_targets.outputs.at(x(), y()));
    if (m_state->target == Target::Tiled && workspace != nullptr && workspace->layoutMode() == LayoutMode::Stacking) {
      view->placement().floatForStacking();
    } else {
      applyTarget();
    }
    if (view->placement().tiled()) {
      dropTiled();
    } else {
      dropFloating(dropX, dropY);
    }
  }

  void WindowMove::applyTarget() {
    View* view = m_state->view;
    switch (m_state->target) {
    case Target::Tiled:
      if (!view->placement().tiled()) {
        // dropTiled inserts it at the drop target, so skip the layout
        // placement setFloating would do on its own.
        view->placement().setFloating(false, false, TilePlacement::Detached);
      }
      break;
    case Target::Floating:
      if (view->placement().pinned()) {
        view->placement().setPinned(false, false);
      }
      if (view->placement().tiled()) {
        view->placement().setFloating(true, false);
      }
      break;
    case Target::Pinned:
      // Pinning a tiled window floats it and remembers to re-tile on unpin.
      view->placement().setPinned(true, false);
      break;
    }
  }

  void WindowMove::dropTiled() {
    hideHint();
    const State& move = *m_state;
    View* view = move.view;
    Workspace* target = move.drop.workspace != nullptr ? move.drop.workspace : move.sourceWorkspace;
    if (target == nullptr) {
      target = view->workspace();
    }
    if (view->mapped()
        && target != nullptr
        && applyDrop(
            *view, *target, move.drop, move.sourceWidth.has_value() ? &*move.sourceWidth : nullptr, /*animate=*/true
        )) {
      m_targets.focus.focusView(view, FocusReason::DragDrop);
    }
    m_grab.reset();
  }

  void WindowMove::dropFloating(int x, int y) {
    refreshDropZone();
    // Kept past the end of the move, which the window settles into the zone after.
    const std::optional<DropZonePreview::Zone> zone = m_zone.zone();
    const FloatingPoint preDrag{m_state->preDragX, m_state->preDragY};
    const wlr_box preDragArea = m_state->preDragArea;
    View* view = m_state->view;
    if (!view->mapped()) {
      m_grab.reset();
      return;
    }

    DesktopOutput* output = m_targets.outputs.at(this->x(), this->y());
    if (ScratchpadManager& scratchpads = m_targets.desktop.scratchpads; scratchpads.contains(view)) {
      scratchpads.finishMove(view, output);
    } else if (
        const WorkspaceGroup* group = output != nullptr ? m_targets.desktop.workspaces.groupOn(output) : nullptr;
        group != nullptr && view->workspace() != group->active()
    ) {
      Workspace* target = group->active();
      view->moveToWorkspace(target);
      target->exitFullscreenForIncomingView(view);
    }
    if (view->placement().tiled()) {
      // A stacking-managed window rejoins tiling on transfer. Its new layout owns the drop geometry.
      m_grab.reset();
      if (Workspace* workspace = view->workspace()) {
        workspace->markArrange();
      }
      m_targets.focus.focusView(view, FocusReason::DragDrop);
      return;
    }
    // Commit the final position after any workspace transfer, including drags whose target was deferred until
    // release, so later restores use the dropped origin. A free drop settles into the grabbable margin here (animated,
    // exactly at release), since the drag itself may have parked the window mostly out of frame.
    const wlr_box usable = view->floatingGeometry().usableArea();
    const FloatingPoint settled = view->floatingGeometry().settleDrop(x, y);

    m_grab.reset();
    // Revalidate on release: a reload or layout change under a stationary pointer can leave a stale preview.
    if (const Workspace* workspace = view->workspace(); zone
        && zone->output == output
        && workspace != nullptr
        && workspace->layoutConfig().stacking.dropZones
        && view->region().canSet(workspace)) {
      const DropZoneAction action = workspace->layoutConfig().stacking.dropZoneActions.forRegion(zone->region);
      if (action != DropZoneAction::None) {
        FloatingMemory normalPosition;
        normalPosition.rememberPositionFraction(preDrag, preDragArea);
        // The restore is a placement too: the remembered fraction can resolve outside the margin on a smaller output.
        const FloatingPoint restore =
            view->floatingGeometry().grabbableOrigin(normalPosition.restoredOrigin(usable).value_or(preDrag), usable);
        const bool placed = action == DropZoneAction::Region
            ? view->region().set(zone->region, restore)
            : view->maximize().setForDrop(restore, action == DropZoneAction::Edges);
        if (!placed) {
          // Client constraints can change after the preview was drawn. Keep the free drop when it no longer fits.
          view->motion().setPosition(settled.x, settled.y);
        }
      }
    }
    m_targets.focus.focusView(view, FocusReason::DragDrop);
  }

  void WindowMove::end() {
    if (m_state && m_state->physics) {
      m_state->view->drag().endPhysics();
    }
    m_ended = std::exchange(m_state, std::nullopt);
  }

  void WindowMove::restore() {
    const std::optional<State> ended = std::exchange(m_ended, std::nullopt);
    if (!ended) {
      return;
    }
    const State& move = *ended;
    View* view = move.view;
    if (!move.pending) {
      view->drag().restoreHome();
      // A drag abandoned outside its drop path (session lock mid-drag, the
      // toplevel-drag detach endings) never runs dropFloating. Settle here
      // exactly like a drop: nothing else re-clamps where the drag parked the
      // window, and the margin must hold without waiting for a usable change.
      if (view->placement().floating()) {
        view->floatingGeometry().settleDrop(view->motion().layoutX(), view->motion().layoutY());
      }
    }
    Workspace* workspace = view->workspace();
    // Puts back a tile the drag left out of the layout by ending without a drop, as when the overview cancels it.
    if (view->mapped()
        && view->placement().tiled()
        && move.tabGroup.tabs.empty()
        && move.sourceColumn >= 0
        && workspace == move.sourceWorkspace
        && workspace->layout().columnOf(view) < 0) {
      returnTile(*workspace, *view, move.sourceColumn, move.sourceRow, move.sourceWidth, move.sourceHeights);
      workspace->markArrange(true);
    }
    if (!move.tabGroup.tabs.empty()) {
      landTabGroup(*view, move.tabGroup, /*closing=*/!view->mapped());
    }
    if (view->mapped() && workspace != nullptr) {
      restoreColumnHeights(*workspace, *view, move.sourceHeights, /*animate=*/true);
    }
  }

  void WindowMove::forgetTab(const View* view) {
    if (m_state && m_state->view != view) {
      std::erase(m_state->tabGroup.tabs, view);
    }
  }

} // namespace umbriel
