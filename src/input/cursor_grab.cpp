#include "config/config.h"
#include "input/cursor.h"
#include "input/cursor_internal.h"
#include "input/event_time.h"
#include "input/gestures.h"
#include "input/seat.h"
#include "input/toplevel_drag.h"
#include "layout/layout.h"
#include "layout/scrolling.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/hint_rect.h"
#include "scene/node.h"
#include "scene/presentation_coords.h"
#include "scene/ssd_frame.h"
#include "server/server.h"
#include "view/size_hints.h"
#include "view/view.h"
#include "wlr.h"
#include "wlr/util/edges.h"
#include "workspace/drop_target.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <linux/input-event-codes.h>
#include <optional>
#include <span>
#include <vector>

namespace umbriel {

  namespace {
    // The workspace a drag drops `view` into: a scratchpad window's own, wherever the pointer is, else the active
    // workspace of the pointer's output.
    Workspace* dropWorkspace(Server& server, View& view, Output* output) {
      if (const ScratchpadManager* scratchpad = server.scratchpadManager();
          scratchpad != nullptr && scratchpad->contains(&view)) {
        return view.workspace();
      }
      return output != nullptr && output->workspaceGroup() != nullptr ? output->workspaceGroup()->active() : nullptr;
    }

    // How far into a tile its edge can be grabbed, so the edge is easy to hit even with small gaps and borders.
    constexpr int kTiledEdgeInset = 4;

    // Whether the workspace's tiles own the point or the topmost node is drawn beneath their scene root.
    bool tilesUncoveredBy(const Server& server, const Workspace& workspace, const wlr_scene_node* node) {
      wlr_scene_tree* scene = &server.scene()->tree;
      if (node == nullptr) {
        return true;
      }
      const View* cover = nullptr;
      for (; node->parent != scene; node = &node->parent->node) {
        if (const SceneNode* tag = sceneNodeFrom(node->parent->node.data);
            cover == nullptr && tag != nullptr && tag->kind == SceneNodeKind::View) {
          cover = static_cast<const View*>(tag);
        }
      }
      if (cover != nullptr && cover->workspace() == &workspace) {
        return cover->tiled() && !cover->layoutFullscreen() && cover->onActiveWorkspace() && !cover->minimized();
      }
      const wlr_scene_node* root =
          &server.sceneRoots().tree(workspace.scratchpad() ? SceneRoot::Scratchpads : SceneRoot::Windows)->node;
      wlr_scene_node* child = nullptr;
      wl_list_for_each(child, &scene->children, link) {
        if (child == node || child == root) {
          return child == node && (child != root || cover == nullptr);
        }
      }
      return false;
    }

    // The pointer does not resize a maximized tile.
    bool maximizedTile(const View* view) {
      const Workspace* workspace = view->workspace();
      return workspace != nullptr && workspace->layout().maximizedView() == view;
    }

    // A tile maximized by its scrolling column, inside the layout's gaps.
    bool maximizedColumn(const View* view) {
      return view->scheduledMaximized()
          && !view->maximizedToEdges()
          && !view->layoutFullscreen()
          && !maximizedTile(view);
    }
  } // namespace

  using cursor_detail::kDoubleClickMsec;
  using cursor_detail::kDoubleClickSlop;

  bool Cursor::isPassthrough() const { return std::holds_alternative<PassthroughGrab>(m_grab); }

  View* Cursor::grabbedView() const {
    if (const auto* grab = std::get_if<MoveGrab>(&m_grab)) {
      return grab->view;
    }
    if (const auto* grab = std::get_if<FloatingResizeGrab>(&m_grab)) {
      return grab->view;
    }
    if (const auto* grab = std::get_if<TiledResizeGrab>(&m_grab)) {
      return grab->view;
    }
    if (const auto* grab = std::get_if<PendingResizeGrab>(&m_grab)) {
      return grab->view;
    }
    return nullptr;
  }

  bool Cursor::isDraggingView(const View* view) const {
    if (view == nullptr) {
      return false;
    }
    const auto* grab = std::get_if<MoveGrab>(&m_grab);
    return grab != nullptr && grab->view == view && !grab->pending;
  }

  bool Cursor::isDraggingIntoLayout() const {
    const auto* grab = std::get_if<MoveGrab>(&m_grab);
    return grab != nullptr && !grab->pending && grab->target == DragTarget::Tiled;
  }

  bool Cursor::isResizingView(const View* view) const {
    if (view == nullptr) {
      return false;
    }
    if (const auto* grab = std::get_if<FloatingResizeGrab>(&m_grab)) {
      return grab->view == view;
    }
    const auto* grab = std::get_if<TiledResizeGrab>(&m_grab);
    return grab != nullptr && grab->view == view;
  }

  bool Cursor::isResizingWorkspace(const Workspace* workspace) const {
    const auto* grab = std::get_if<TiledResizeGrab>(&m_grab);
    return workspace != nullptr && grab != nullptr && grab->workspace == workspace;
  }

  bool Cursor::isEdgeResizingWorkspace(const Workspace* workspace) const {
    const auto* grab = std::get_if<TiledResizeGrab>(&m_grab);
    return isResizingWorkspace(workspace) && grab->edgeDrag;
  }

  bool Cursor::beginMove(View* view, uint32_t button, bool deferUntilThreshold) {
    if (view == nullptr || !view->mapped() || button == 0) {
      return false;
    }
    // An attached dialog's place is its parent's, so dragging it drags the window it lives in.
    view = view->placementRoot();
    const bool blocked = view->resolvedRules().blockMove.value_or(false);
    if (blocked && !deferUntilThreshold) {
      return false;
    }
    if (!isPassthrough()) {
      resetMode();
    }
    bool tiled = view->tiled();
    if (ScratchpadManager* scratchpad = m_server->scratchpadManager();
        scratchpad != nullptr && !tiled && !blocked && scratchpad->contains(view)) {
      view->restoreMaximizedForMove();
    }

    if (!tiled && (view->region() || view->floatingMaximized())) {
      deferUntilThreshold = true;
    }
    setActiveConstraint(nullptr);
    const bool pinned = !tiled && view->pinned();
    // A pinned window is floating, but it remembers whether it was tiled when
    // it got pinned, and that is where unpinning it puts it back.
    const bool tiledUnderneath = tiled || (pinned && view->restoresTiledOnUnpin());
    const wlr_fbox presented = view->fractionalPresentedBox();
    MoveGrab grab{
        .view = view,
        .offsetX = m_cursor->x - presented.x,
        .offsetY = m_cursor->y - presented.y,
        .target = tiled ? DragTarget::Tiled : (pinned ? DragTarget::Pinned : DragTarget::Floating),
        .stackingLayout = !tiled
            && !pinned
            && view->workspace() != nullptr
            && view->workspace()->layoutMode() == LayoutMode::Stacking,
        .unpinned = tiledUnderneath ? DragTarget::Tiled : DragTarget::Floating,
        .sourceWorkspace = tiled ? view->workspace() : nullptr,
        .sourceColumn = -1,
        .sourceRow = -1,
        .sourceWidth = std::nullopt,
        .sourceHeights = {},
        .drop = {},
        .region = std::nullopt,
        .preDragX = view->layoutTargetX(),
        .preDragY = view->layoutTargetY(),
        .preDragArea = view->floatingUsableArea(),
        .pending = tiled || deferUntilThreshold,
        .startX = m_cursor->x,
        .startY = m_cursor->y,
        .lastX = m_cursor->x,
        .lastY = m_cursor->y,
        .tabGroup = {},
        .moveBlocked = blocked,
    };
    if (grab.sourceWorkspace != nullptr) {
      grab.sourceColumn = grab.sourceWorkspace->layout().columnOf(view);
      grab.sourceRow = grab.sourceWorkspace->layout().rowOf(view);
      grab.sourceWidth = captureDropColumnWidth(*grab.sourceWorkspace, view);
      grab.drop = {
          .workspace = grab.sourceWorkspace,
          .column = std::max(0, grab.sourceColumn),
      };
    }
    m_grab = grab;
    m_grabButton = button;
    if (!grab.pending) {
      view->enterDragPresentation();
      std::get<MoveGrab>(m_grab).physics = view->beginDragPhysics(grab.offsetX, grab.offsetY);
    }
    updateInteractiveCursor(view);
    return true;
  }

  void Cursor::beginToplevelDrag(View* view, int x, int y, bool tileOnDrop) {
    const uint32_t button = m_server->seat()->wlr()->pointer_state.grab_button;
    if (!beginMove(view, button)) {
      return;
    }
    m_toplevelDrag = true;
    auto& grab = std::get<MoveGrab>(m_grab);
    grab.offsetX = x;
    grab.offsetY = y;
    if (tileOnDrop && !view->pinned()) {
      grab.target = DragTarget::Tiled;
      grab.sourceWorkspace = view->workspace();
    }
    if (grab.pending) {
      beginDrag(grab);
    }
    processMotion(monotonicMsec(), m_cursor->x, m_cursor->y, false);
  }

  void Cursor::finishToplevelDrag(bool place) {
    if (!m_toplevelDrag) {
      return;
    }
    if (place && !m_server->sessionLocked()) {
      finishMove();
    } else {
      resetMode();
    }
  }

  bool Cursor::beginResize(View* view, uint32_t edges, uint32_t button, bool edgeDrag) {
    if (view == nullptr || !view->mapped() || button == 0) {
      return false;
    }
    if (!isPassthrough()) {
      resetMode();
    }
    bool tiled = view->tiled();

    if (tiled) {
      Workspace* workspace = view->workspace();
      if (workspace == nullptr || workspace->group() == nullptr || workspace->group()->output() == nullptr) {
        refreshInteractiveCursor();
        return false;
      }
      Layout& layout = workspace->layout();
      uint32_t resolvedEdges = 0;
      if (edgeDrag) {
        resolvedEdges = edges;
      } else if (edges != 0 && !maximizedTile(view)) {
        resolvedEdges = layout.resolveResizeEdges(view, edges, m_cursor->x, m_cursor->y);
      } else {
        resolvedEdges = tiledResizeEdges(view, m_cursor->x, m_cursor->y);
      }
      if (resolvedEdges == 0) {
        revealClickedTile(view);
        refreshInteractiveCursor();
        return false;
      }
      setActiveConstraint(nullptr);
      if (view->maximizedToEdges()) {
        view->setMaximizedToEdges(false, false);
      }
      const wlr_box usable = workspace->tiledArea();
      std::unique_ptr<ResizeGrab> session = layout.beginResize(view, resolvedEdges, usable);
      if (session == nullptr) {
        refreshInteractiveCursor();
        return false;
      }
      if (session->unmaximizeOnBegin()) {
        view->setMaximizedState(false);
      }
      if (edgeDrag) {
        // An edge drag grows a tile no further than maximizing it would.
        session->limitToViewport();
      }
      m_grab = TiledResizeGrab{
          .view = view,
          .workspace = workspace,
          .startX = m_cursor->x,
          .startY = m_cursor->y,
          .edges = resolvedEdges,
          .session = std::move(session),
          .edgeDrag = edgeDrag,
      };
      m_grabButton = button;
      updateInteractiveCursor(view);
      return true;
    }
    if (edges == 0) {
      refreshInteractiveCursor();
      return false;
    }
    setActiveConstraint(nullptr);
    if (view->maximizedToEdges()) {
      view->setMaximizedToEdges(false, false);
    }

    const wlr_fbox presented = view->fractionalPresentedBox();
    const wlr_box geometry = roundedBox(presented);
    const double borderX = presented.x + ((edges & WLR_EDGE_RIGHT) != 0 ? presented.width : 0.0);
    const double borderY = presented.y + ((edges & WLR_EDGE_BOTTOM) != 0 ? presented.height : 0.0);
    m_grab = FloatingResizeGrab{
        .view = view,
        .offsetX = m_cursor->x - borderX,
        .offsetY = m_cursor->y - borderY,
        .geometryX = geometry.x,
        .geometryY = geometry.y,
        .geometryWidth = geometry.width,
        .geometryHeight = geometry.height,
        .edges = edges,
    };
    m_grabButton = button;
    view->beginFloatingResize(edges);
    view->beginResizePhysics(edges);
    updateInteractiveCursor(view);
    return true;
  }

  std::optional<uint32_t>
  Cursor::clientPointerGrabButton(const View* view, wlr_seat_client* seatClient, uint32_t serial) const {
    if (view == nullptr || !isPassthrough()) {
      return std::nullopt;
    }
    wlr_seat* seat = m_server->seat()->wlr();
    wlr_surface* focused = seat->pointer_state.focused_surface;
    if (seat->drag != nullptr
        || wlr_seat_pointer_has_grab(seat)
        || focused == nullptr
        || wlr_surface_get_root_surface(focused) != view->rootSurface()
        || seat->pointer_state.button_count != 1) {
      return std::nullopt;
    }
    // X11 requests carry no seat client or serial; the pressed pointer on the window is their only credential.
    if (seatClient == nullptr) {
      return view->xwayland() ? std::optional(seat->pointer_state.grab_button) : std::nullopt;
    }
    if (seatClient->seat != seat || !wlr_seat_validate_pointer_grab_serial(seat, focused, serial)) {
      return std::nullopt;
    }
    return seat->pointer_state.grab_button;
  }

  void Cursor::beginClientMove(View* view, wlr_seat_client* seatClient, uint32_t serial) {
    const std::optional<uint32_t> button = clientPointerGrabButton(view, seatClient, serial);
    if (!button.has_value()
        || *button == 0
        || !m_clientPointerPress
        || m_clientPointerPress->button != *button
        || m_clientPointerPress->serial != m_server->seat()->wlr()->pointer_state.grab_serial
        || !beginMove(view, *button, true)) {
      return;
    }
    auto& grab = std::get<MoveGrab>(m_grab);
    grab.startX = m_clientPointerPress->x;
    grab.startY = m_clientPointerPress->y;
    // Clients request moves from their own title bars (GTK header bars, a browser's tab strip).
    grab.titleBar = true;
    // xdg-shell transfers this device away from the client for an accepted
    // interactive operation. The notify variant also retires wlroots' implicit
    // button grab; m_grabButton keeps the raw release needed to finish ours.
    wlr_seat_pointer_notify_clear_focus(m_server->seat()->wlr());
    // The client may already have crossed the threshold before requesting the move. Promote it now without another
    // motion event, keeping the current pointer grip instead of jumping back to the press position.
    processMotion(monotonicMsec(), m_cursor->x, m_cursor->y, false);
  }

  void Cursor::beginClientResize(View* view, wlr_seat_client* seatClient, uint32_t serial, uint32_t edges) {
    const std::optional<uint32_t> button = clientPointerGrabButton(view, seatClient, serial);
    if (!button.has_value() || *button == 0 || !beginResize(view, edges, *button)) {
      return;
    }
    wlr_seat_pointer_notify_clear_focus(m_server->seat()->wlr());
  }

  bool Cursor::isModRightDoubleClick(uint32_t timeMsec, const View* view) const {
    return m_lastModRightClick.view == view
        && timeMsec - m_lastModRightClick.timeMsec <= kDoubleClickMsec
        && std::abs(m_cursor->x - m_lastModRightClick.x) <= kDoubleClickSlop
        && std::abs(m_cursor->y - m_lastModRightClick.y) <= kDoubleClickSlop;
  }

  void Cursor::recordModRightClick(uint32_t timeMsec, View* view) {
    m_lastModRightClick = ModRightClick{timeMsec, m_cursor->x, m_cursor->y, view};
  }

  void Cursor::promotePendingResize(double nextX, double nextY) {
    const auto* pending = std::get_if<PendingResizeGrab>(&m_grab);
    if (pending == nullptr) {
      return;
    }
    if (m_server->sessionLocked()) {
      resetMode();
      return;
    }
    if (std::abs(nextX - pending->startX) <= kDoubleClickSlop
        && std::abs(nextY - pending->startY) <= kDoubleClickSlop) {
      return;
    }
    const PendingResizeGrab grab = *pending;
    // A drag is not a double-click's first press.
    m_lastModRightClick = ModRightClick{};
    beginResize(grab.view, grab.edges, grab.button, grab.edgeDrag);
  }

  void Cursor::processMove() {
    auto* grab = std::get_if<MoveGrab>(&m_grab);
    if (grab == nullptr || grab->view == nullptr) {
      resetMode();
      return;
    }
    grab->view->setDragPosition(
        static_cast<int>(m_cursor->x - grab->offsetX), static_cast<int>(m_cursor->y - grab->offsetY),
        grab->stackingLayout
    );
    if (grab->physics) {
      grab->view->moveDragPhysics(m_cursor->x - grab->lastX, m_cursor->y - grab->lastY);
      grab->lastX = m_cursor->x;
      grab->lastY = m_cursor->y;
    }
    presentGrabbedViewSpanning();
  }

  void Cursor::presentGrabbedViewSpanning() {
    View* view = grabbedView();
    if (view == nullptr) {
      return;
    }
    // A window dragged across a monitor boundary must span both outputs, not be
    // clipped to one. Native per-output rendering draws each half.
    view->setNodeEnabled(true);
    view->applyDragPresentation();
  }

  void Cursor::beginDrag(MoveGrab& grab) {
    bool restoredForMove = false;
    if (grab.target == DragTarget::Floating && (grab.view->floatingMaximized() || grab.view->region())) {
      restoredForMove = true;
      View* view = grab.view;
      const int width = view->floatingSize()[0];
      const double fraction =
          width > 0 ? std::clamp((grab.startX - view->fractionalPresentedBox().x) / width, 0.0, 1.0) : 0.5;
      view->restoreMaximizedForMove();
      view->clearRegion(false);
      grab.preDragX = view->layoutTargetX();
      grab.preDragY = view->layoutTargetY();
      const auto restored = view->floatingSize();
      grab.offsetX = fraction * restored[0];
      const int h = view->titleBarHeight();
      if (h > 0) {
        grab.offsetY = std::clamp(grab.offsetY, -static_cast<double>(h), -1.0);
      }
      view->setDragPosition(m_cursor->x - grab.offsetX, m_cursor->y - grab.offsetY, grab.stackingLayout);
    }
    m_lastTitleBarClick = {};
    grab.pending = false;
    if (grab.sourceWorkspace != nullptr) {
      grab.sourceHeights = captureColumnHeights(*grab.sourceWorkspace, *grab.view);
      if (grab.carryTabGroup) {
        grab.tabGroup = liftTabGroup(*grab.sourceWorkspace, *grab.view);
        if (!grab.tabGroup.tabs.empty()) {
          grab.sourceWidth = grab.tabGroup.home.width;
        }
      }
      grab.sourceWorkspace->layoutDetach(grab.view, true);
    }
    grab.view->enterDragPresentation(restoredForMove);
    grab.physics = grab.view->beginDragPhysics(grab.offsetX, grab.offsetY);
    grab.lastX = m_cursor->x;
    grab.lastY = m_cursor->y;
    updateInteractiveCursor(grab.view);
  }

  bool Cursor::beginScrollDrag(uint32_t button, Workspace* workspace) {
    Gestures* gestures = m_server->gestures();
    const bool started = workspace != nullptr ? gestures->beginPointerScroll(workspace)
                                              : gestures->beginPointerScroll(m_cursor->x, m_cursor->y);
    if (!started) {
      return false;
    }
    // A pending title bar move hands its press over to the pan and ends as a click would.
    if (!isPassthrough()) {
      resetMode();
    }
    setActiveConstraint(nullptr);
    m_grab = ScrollDragGrab{
        .button = button,
        .lastX = m_cursor->x,
        .lastY = m_cursor->y,
    };
    m_grabButton = button;
    setCompositorCursor("grabbing");
    clearPointerFocus();
    return true;
  }

  bool Cursor::beginTitleBarScroll(const MoveGrab& grab, uint32_t timeMsec) {
    Workspace* workspace = grab.view->workspace();
    if (!config().layout.scrolling.titleBarPan
        || !grab.titleBar
        || grab.target != DragTarget::Tiled
        || workspace == nullptr
        || workspace->scrollingLayout() == nullptr) {
      return false;
    }
    // The first motion past the threshold decides once: mostly along the strip pans it, anything else moves the window.
    const double dx = m_cursor->x - grab.startX;
    const double dy = m_cursor->y - grab.startY;
    const bool vertical = workspace->scrollingVertical();
    if (std::abs(vertical ? dy : dx) <= std::abs(vertical ? dx : dy)) {
      return false;
    }
    // `grab` lives in m_grab, which the pan replaces, so only copies are used from here on. The tile's own strip pans
    // even when the pointer has already crossed onto another output.
    if (!beginScrollDrag(m_grabButton, workspace)) {
      return false;
    }
    // A pan is no click, so it must not arm a title bar double-click; beginDrag() clears this for a move.
    m_lastTitleBarClick = {};
    // Apply the travel spent below the threshold so the strip catches up with the pointer.
    m_server->gestures()->updatePointerScroll(dx, dy, timeMsec);
    return true;
  }

  void Cursor::showMoveHint(Output* output, const wlr_box& box) {
    m_server->insertHint().show(output, box, config().appearance.cornerRadius);
    if (View* view = grabbedView(); isDraggingView(view)) {
      view->setDragHintVisible(true);
    }
  }

  void Cursor::hideMoveHint() {
    m_server->hideInsertHint();
    if (View* view = grabbedView(); isDraggingView(view)) {
      view->setDragHintVisible(false);
    }
  }

  void Cursor::updateDropTarget() {
    auto* grab = std::get_if<MoveGrab>(&m_grab);
    if (grab == nullptr || grab->view == nullptr || grab->pending) {
      return;
    }
    // Only a drop back into the strip has a target to draw and choose.
    if (grab->target != DragTarget::Tiled) {
      return;
    }
    wlr_output* wlrOutput = wlr_output_layout_output_at(m_server->outputLayout(), m_cursor->x, m_cursor->y);
    Output* output = m_server->outputFromWlr(wlrOutput);
    if (output == nullptr || output->workspaceGroup() == nullptr || output->workspaceGroup()->active() == nullptr) {
      return;
    }

    double sx = 0;
    double sy = 0;
    wlr_surface* surface = nullptr;
    LayerSurface* layer = nullptr;
    m_server->focus().viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);
    if (layer != nullptr) {
      return;
    }

    Workspace* workspace = dropWorkspace(*m_server, *grab->view, output);
    if (workspace == nullptr) {
      return;
    }
    grab->drop = computeDropTarget(
        *workspace, m_cursor->x, m_cursor->y, grab->view,
        DropTargetOptions{
            .clipHintToUsable = true,
            .reserveScrollingViewportEdges = true,
            .endpointGapsOutsideColumns = false,
        }
    );
    if (grab->drop.hintBox.width > 0 && grab->drop.hintBox.height > 0) {
      showMoveHint(output, grab->drop.hintBox);
    } else {
      hideMoveHint();
    }
    grab->view->raiseToTop();
  }

  void Cursor::clearDropZonePreview() {
    if (m_dropZoneDwellTimer != nullptr) {
      wl_event_source_timer_update(m_dropZoneDwellTimer, 0);
    }
    if (auto* grab = std::get_if<MoveGrab>(&m_grab)) {
      if (grab->region) {
        hideMoveHint();
      }
      grab->region.reset();
      grab->regionOutput = nullptr;
      grab->dwellOutput = nullptr;
      grab->dwellEdges = 0;
      grab->dwellReady = false;
    }
  }

  int Cursor::onDropZoneDwellTimer(void* data) {
    auto* self = static_cast<Cursor*>(data);
    if (auto* grab = std::get_if<MoveGrab>(&self->m_grab)) {
      grab->dwellReady = true;
      self->updateDropZonePreview();
    }
    return 0;
  }

  void Cursor::refreshDropZonePreview() { updateDropZonePreview(); }

  void Cursor::updateDropZonePreview() {
    auto* grab = std::get_if<MoveGrab>(&m_grab);
    if (grab == nullptr
        || grab->pending
        || grab->view == nullptr
        || grab->target != DragTarget::Floating
        || m_toplevelDrag
        || m_server->seat()->wlr()->drag != nullptr) {
      clearDropZonePreview();
      return;
    }
    Output* output =
        m_server->outputFromWlr(wlr_output_layout_output_at(m_server->outputLayout(), m_cursor->x, m_cursor->y));
    if (output == nullptr || output->workspaceGroup() == nullptr) {
      clearDropZonePreview();
      return;
    }
    // The destination workspace decides, not the drag's saved source-layout flag.
    const Workspace* workspace = dropWorkspace(*m_server, *grab->view, output);
    if (workspace == nullptr || !workspace->layoutConfig().stacking.dropZones || !grab->view->canSetRegion(workspace)) {
      clearDropZonePreview();
      return;
    }
    const DropZoneActions& zones = workspace->layoutConfig().stacking.dropZoneActions;
    const wlr_box area = output->layoutBox();
    uint32_t shared = 0;
    const auto adjacent = [&](double x, double y) {
      wlr_output* other = wlr_output_layout_output_at(m_server->outputLayout(), x, y);
      return other != nullptr && other != output->wlr();
    };
    if (m_cursor->x - area.x < kDropZoneEdge && adjacent(area.x - 1, m_cursor->y)) {
      shared |= WLR_EDGE_LEFT;
    }
    if (area.x + area.width - m_cursor->x <= kDropZoneEdge && adjacent(area.x + area.width, m_cursor->y)) {
      shared |= WLR_EDGE_RIGHT;
    }
    if (m_cursor->y - area.y < kDropZoneEdge && adjacent(m_cursor->x, area.y - 1)) {
      shared |= WLR_EDGE_TOP;
    }
    if (area.y + area.height - m_cursor->y <= kDropZoneEdge && adjacent(m_cursor->x, area.y + area.height)) {
      shared |= WLR_EDGE_BOTTOM;
    }
    if (grab->dwellOutput != output || grab->dwellEdges != shared) {
      if (m_dropZoneDwellTimer != nullptr) {
        wl_event_source_timer_update(m_dropZoneDwellTimer, 0);
      }
      grab->dwellOutput = output;
      grab->dwellEdges = shared;
      grab->dwellReady = false;
      if (shared != 0) {
        if (m_dropZoneDwellTimer == nullptr) {
          m_dropZoneDwellTimer =
              wl_event_loop_add_timer(wl_display_get_event_loop(m_server->display()), onDropZoneDwellTimer, this);
        }
        if (m_dropZoneDwellTimer != nullptr) {
          wl_event_source_timer_update(m_dropZoneDwellTimer, kDropZoneDwellMs);
        }
      }
    }
    const auto hit = dropZoneAt(area, m_cursor->x, m_cursor->y, grab->dwellReady ? 0 : shared);
    // A zone that catches nothing leaves the drop free instead of handing the pointer to a neighboring zone.
    const DropZoneAction action = hit ? zones.forRegion(*hit) : DropZoneAction::None;
    if (action == DropZoneAction::None) {
      grab->region.reset();
      grab->regionOutput = nullptr;
      hideMoveHint();
      return;
    }
    std::optional<wlr_box> content;
    if (action == DropZoneAction::Region) {
      content = grab->view->floatingRegionBox(*hit, output->usableArea(), &workspace->layoutConfig());
    } else {
      // The zone maximizes: the preview shows the box the window will take, not the region.
      content = grab->view->floatingMaximizedBox(
          output->usableArea(), action == DropZoneAction::Edges, grab->view->titleBarHeight(),
          &workspace->layoutConfig()
      );
    }
    if (!content || content->width <= 0 || content->height <= 0) {
      grab->region.reset();
      grab->regionOutput = nullptr;
      hideMoveHint();
      return;
    }
    const int bar = grab->view->titleBarHeight();
    content->y -= bar;
    content->height += bar;
    grab->region = hit;
    grab->regionOutput = output;
    showMoveHint(output, *content);
  }

  void Cursor::finishMove() {
    auto* grab = std::get_if<MoveGrab>(&m_grab);
    if (grab == nullptr || grab->view == nullptr || !grab->view->mapped()) {
      resetMode();
      return;
    }
    View* view = grab->view;
    if (grab->physics) {
      view->endDragPhysics();
    }
    // Where the drag left the window. Read before the state change: becoming
    // floating re-places the window at its remembered origin, immediately when
    // position animations are off.
    const int dropX = view->layoutX();
    const int dropY = view->layoutY();
    // State first, placement second: a window that refused the drag's target
    // (a fullscreen window cannot be pinned) is still tiled here and drops back
    // into the layout rather than staying detached.
    Output* destination =
        m_server->outputFromWlr(wlr_output_layout_output_at(m_server->outputLayout(), m_cursor->x, m_cursor->y));
    Workspace* workspace = dropWorkspace(*m_server, *view, destination);
    if (grab->target == DragTarget::Tiled && workspace != nullptr && workspace->layoutMode() == LayoutMode::Stacking) {
      view->floatForStackingLayout();
    } else {
      applyDragTarget(*grab);
    }
    if (view->tiled()) {
      finishTileMove();
    } else {
      finishFloatMove(dropX, dropY);
    }
  }

  void Cursor::applyDragTarget(const MoveGrab& grab) {
    View* view = grab.view;
    switch (grab.target) {
    case DragTarget::Tiled:
      if (!view->tiled()) {
        // finishTileMove inserts it at the drop target, so skip the layout
        // placement setFloating would do on its own.
        view->setFloating(false, false, View::TilePlacement::Detached);
      }
      break;
    case DragTarget::Floating:
      if (view->pinned()) {
        view->setPinned(false, false);
      }
      if (view->tiled()) {
        view->setFloating(true, false);
      }
      break;
    case DragTarget::Pinned:
      // Pinning a tiled window floats it and remembers to re-tile on unpin.
      view->setPinned(true, false);
      break;
    }
  }

  void Cursor::finishTileMove() {
    hideMoveHint();
    auto* grab = std::get_if<MoveGrab>(&m_grab);
    if (grab == nullptr) {
      resetMode();
      return;
    }
    View* view = grab->view;
    Workspace* target = grab->drop.workspace != nullptr ? grab->drop.workspace : grab->sourceWorkspace;
    if (target == nullptr && view != nullptr) {
      target = view->workspace();
    }
    if (view != nullptr && view->mapped() && target != nullptr) {
      applyDrop(
          *m_server, *view, *target, grab->drop, grab->sourceWidth.has_value() ? &*grab->sourceWidth : nullptr,
          /*animate=*/true
      );
    }
    resetMode();
  }

  void Cursor::finishFloatMove(int x, int y) {
    updateDropZonePreview();
    const auto* grab = std::get_if<MoveGrab>(&m_grab);
    const auto region = grab != nullptr ? grab->region : std::nullopt;
    Output* regionOutput = grab != nullptr ? grab->regionOutput : nullptr;
    const int preDragX = grab != nullptr ? grab->preDragX : x;
    const int preDragY = grab != nullptr ? grab->preDragY : y;
    const wlr_box preDragArea = grab != nullptr ? grab->preDragArea : wlr_box{};
    View* view = grabbedView();
    if (view == nullptr || !view->mapped()) {
      resetMode();
      return;
    }

    wlr_output* wlrOutput = wlr_output_layout_output_at(m_server->outputLayout(), m_cursor->x, m_cursor->y);
    Output* output = m_server->outputFromWlr(wlrOutput);
    if (ScratchpadManager* scratchpad = m_server->scratchpadManager();
        scratchpad != nullptr && scratchpad->contains(view)) {
      scratchpad->finishMove(view, output);
    } else if (output != nullptr && output->workspaceGroup() != nullptr) {
      if (Workspace* target = output->workspaceGroup()->active(); view->workspace() != target) {
        view->moveToWorkspace(target);
        target->exitFullscreenForIncomingView(view);
      }
    }
    if (view->tiled()) {
      // A stacking-managed window rejoins tiling on transfer. Its new layout owns the drop geometry.
      resetMode();
      if (Workspace* workspace = view->workspace()) {
        workspace->markArrange();
      }
      m_server->focus().focusView(view, FocusReason::DragDrop);
      return;
    }
    // Commit the final position after any workspace transfer, including drags whose target was deferred until
    // release, so later restores use the dropped origin. A free drop settles into the grabbable margin here (animated,
    // exactly at release), since the drag itself may have parked the window mostly out of frame.
    const wlr_box usable = view->floatingUsableArea();
    const FloatingPoint settled = view->settleFloatingDrop(x, y);

    resetMode();
    const Workspace* workspace = view->workspace();
    // Revalidate on release: a reload or layout change under a stationary pointer can leave a stale preview.
    if (region
        && regionOutput == output
        && workspace != nullptr
        && workspace->layoutConfig().stacking.dropZones
        && view->canSetRegion(workspace)) {
      const DropZoneAction action = workspace->layoutConfig().stacking.dropZoneActions.forRegion(*region);
      if (action != DropZoneAction::None) {
        FloatingGeometry normalPosition;
        normalPosition.rememberPositionFraction({preDragX, preDragY}, preDragArea);
        // The restore is a placement too: the remembered fraction can resolve outside the margin on a smaller output.
        const FloatingPoint restore = view->grabbableOrigin(
            normalPosition.restoredOrigin(usable).value_or(FloatingPoint{preDragX, preDragY}), usable
        );
        const bool placed = action == DropZoneAction::Region
            ? view->setRegion(*region, restore)
            : view->setMaximizedForDrop(restore, action == DropZoneAction::Edges);
        if (!placed) {
          // Client constraints can change after the preview was drawn. Keep the free drop when it no longer fits.
          view->setPosition(settled.x, settled.y);
        }
      }
    }
    m_server->focus().focusView(view, FocusReason::DragDrop);
  }

  void Cursor::toggleDragTarget(uint32_t button) {
    // The drag owns its initiating button, so the other main button is the one
    // free to retarget it.
    const uint32_t toggleButton = m_grabButton == BTN_LEFT ? BTN_RIGHT : BTN_LEFT;
    if (button != toggleButton) {
      return;
    }
    const WindowDragToggle toggle = config().input.windowDragToggle;
    if (toggle == WindowDragToggle::None) {
      return;
    }
    auto* grab = std::get_if<MoveGrab>(&m_grab);
    if (grab == nullptr || grab->view == nullptr || !grab->view->mapped()) {
      return;
    }
    // A `block_move` drag is never retargeted.
    if (grab->moveBlocked) {
      return;
    }
    // A scratchpad window has no layout to be dropped into.
    if (ScratchpadManager* scratchpad = m_server->scratchpadManager();
        scratchpad != nullptr && scratchpad->contains(grab->view)) {
      return;
    }
    if (grab->pending) {
      beginDrag(*grab);
    }

    clearDropZonePreview();
    if (toggle == WindowDragToggle::Pinned) {
      grab->target = grab->target == DragTarget::Pinned ? grab->unpinned : DragTarget::Pinned;
    } else {
      grab->target = grab->target == DragTarget::Tiled ? DragTarget::Floating : DragTarget::Tiled;
    }

    if (grab->target == DragTarget::Tiled) {
      processMove();
      updateDropTarget();
      return;
    }
    hideMoveHint();
    retargetDragSize(*grab);
  }

  void Cursor::retargetDragSize(MoveGrab& grab) {
    View* view = grab.view;
    const auto [width, height] = view->floatingRestoreSize();
    if (width <= 0 || height <= 0) {
      processMove();
      return;
    }
    // Keep the pointer's grip on the window: it stays over the same fraction of
    // the window it grabbed, whatever the drop resizes it to.
    const int presentedWidth = view->presentation().width();
    const int presentedHeight = view->presentation().height();
    if (presentedWidth > 0 && presentedHeight > 0) {
      grab.offsetX *= static_cast<double>(width) / presentedWidth;
      grab.offsetY *= static_cast<double>(height) / presentedHeight;
    }
    view->requestFloatingSize(width, height);
    view->beginResizeAnimation(width, height);
    if (grab.physics) {
      view->setDragPhysicsGrab(grab.offsetX, grab.offsetY);
    }
    processMove();
  }

  void Cursor::processResize() {
    auto* grab = std::get_if<FloatingResizeGrab>(&m_grab);
    if (grab == nullptr || grab->view == nullptr) {
      resetMode();
      return;
    }
    const double borderX = m_cursor->x - grab->offsetX;
    const double borderY = m_cursor->y - grab->offsetY;
    int newLeft = grab->geometryX;
    int newRight = grab->geometryX + grab->geometryWidth;
    int newTop = grab->geometryY;
    int newBottom = grab->geometryY + grab->geometryHeight;
    const SizeHints hints = grab->view->sizeHints();

    if ((grab->edges & WLR_EDGE_TOP) != 0) {
      newTop = static_cast<int>(borderY);
      if (newBottom - newTop < hints.minHeight) {
        newTop = newBottom - hints.minHeight;
      }
      if (hints.maxHeight > 0 && newBottom - newTop > hints.maxHeight) {
        newTop = newBottom - hints.maxHeight;
      }
    } else if ((grab->edges & WLR_EDGE_BOTTOM) != 0) {
      newBottom = static_cast<int>(borderY);
      if (newBottom - newTop < hints.minHeight) {
        newBottom = newTop + hints.minHeight;
      }
      if (hints.maxHeight > 0 && newBottom - newTop > hints.maxHeight) {
        newBottom = newTop + hints.maxHeight;
      }
    }

    if ((grab->edges & WLR_EDGE_LEFT) != 0) {
      newLeft = static_cast<int>(borderX);
      if (newRight - newLeft < hints.minWidth) {
        newLeft = newRight - hints.minWidth;
      }
      if (hints.maxWidth > 0 && newRight - newLeft > hints.maxWidth) {
        newLeft = newRight - hints.maxWidth;
      }
    } else if ((grab->edges & WLR_EDGE_RIGHT) != 0) {
      newRight = static_cast<int>(borderX);
      if (newRight - newLeft < hints.minWidth) {
        newRight = newLeft + hints.minWidth;
      }
      if (hints.maxWidth > 0 && newRight - newLeft > hints.maxWidth) {
        newRight = newLeft + hints.maxWidth;
      }
    }

    grab->view->resizeFloating(newRight - newLeft, newBottom - newTop);
  }

  void Cursor::revealClickedTile(View* view) {
    Workspace* workspace = view->workspace();
    if (view->tiled() && workspace != nullptr && workspace->focusedView() == view) {
      workspace->ensureFocusedVisible();
      workspace->markArrange(true);
    }
  }

  uint32_t Cursor::tiledResizeEdges(View* view, double x, double y) const {
    Workspace* workspace = view->workspace();
    if (workspace == nullptr
        || workspace->group() == nullptr
        || workspace->group()->output() == nullptr
        || maximizedTile(view)) {
      return 0;
    }
    const wlr_box presented = roundedBox(view->fractionalPresentedBox());
    const wlr_box visible = workspace->usableArea();
    wlr_box reachable{};
    if (!wlr_box_intersection(&reachable, &presented, &visible)) {
      return 0;
    }
    return workspace->layout().sanitizeResizeEdges(view, resizeEdgesForPoint(reachable, x, y));
  }

  std::optional<Cursor::TiledEdgeHit> Cursor::tiledEdgeAtPointer() const {
    if (!config().input.tiledEdgeResize
        || m_server->focus().exclusiveKeyboardLayer() != nullptr
        || pointerFocusPinned()
        || m_activeConstraint != nullptr) {
      return std::nullopt;
    }
    wlr_surface* surface = nullptr;
    LayerSurface* layer = nullptr;
    double sx = 0;
    double sy = 0;
    const View* under = m_server->focus().viewAt(m_cursor->x, m_cursor->y, &surface, &sx, &sy, &layer);
    if (cursor_detail::tabBarHitAt(*m_server, m_cursor->x, m_cursor->y, surface, under, layer)) {
      return std::nullopt;
    }
    const Output* output =
        m_server->outputFromWlr(wlr_output_layout_output_at(m_server->outputLayout(), m_cursor->x, m_cursor->y));
    const wlr_scene_node* cover = wlr_scene_node_at(&m_server->scene()->tree.node, m_cursor->x, m_cursor->y, &sx, &sy);
    const auto hitWorkspace = [this, under, surface, cover](Workspace* workspace) -> std::optional<TiledEdgeHit> {
      if (workspace == nullptr || !tilesUncoveredBy(*m_server, *workspace, cover)) {
        return std::nullopt;
      }
      const Layout& layout = workspace->layout();
      std::vector<View*> tiles;
      for (const Column& column : layout.columns()) {
        for (View* view : column.views) {
          if (view->onActiveWorkspace() && !view->minimized() && !hiddenTab(column, view) && !view->layoutCovered()) {
            tiles.push_back(view);
          }
        }
      }
      const auto fixedTiles = std::ranges::stable_partition(tiles, [](const View* view) {
        return !view->scheduledMaximized() && !view->layoutFullscreen();
      });
      const size_t resizableCount = tiles.size() - fixedTiles.size();
      std::vector<wlr_box> boxes;
      boxes.reserve(tiles.size());
      for (const View* view : tiles) {
        boxes.push_back(workspace->scrolledTileBox(view));
      }
      const int spacing = workspace->layoutConfig().totalGap;
      auto hit = tileEdgeAt(boxes, spacing, kTiledEdgeInset, m_cursor->x, m_cursor->y);
      const std::span<const wlr_box> allBoxes = boxes;
      if (hit && hit->tile >= resizableCount) {
        // The tile across the gap from a maximized or fullscreen one owns all of it.
        hit = tileEdgeAt(allBoxes.first(resizableCount), 2 * spacing, kTiledEdgeInset, m_cursor->x, m_cursor->y);
      }
      const auto onScreen = [area = workspace->usableArea()](const wlr_box& box) {
        wlr_box shown{};
        return wlr_box_intersection(&shown, &box, &area);
      };
      if (!hit || !onScreen(boxes[hit->tile])) {
        // With no tile on screen across, a maximized column owns the gap around its window, out to the screen edge.
        // The window keeps its own clicks.
        for (size_t index = resizableCount; index < tiles.size(); ++index) {
          if (!maximizedColumn(tiles[index]) || !onScreen(boxes[index])) {
            continue;
          }
          if (const auto own = tileEdgeAt(allBoxes.subspan(index, 1), 2 * spacing, 0, m_cursor->x, m_cursor->y)) {
            hit = TileEdgeHit{.tile = index, .edges = own->edges};
            break;
          }
        }
      }
      if (!hit) {
        return std::nullopt;
      }
      View* view = tiles[hit->tile];
      // A popup or another window on this workspace keeps its clicks, but a scratchpad gap can draw over a window
      // in the ordinary workspace below.
      if (under != nullptr
          && under->workspace() == workspace
          && (under != view || cursor_detail::isXdgPopupSurface(surface))) {
        return std::nullopt;
      }
      const uint32_t edges = layout.sanitizeEdgeDragEdges(view, hit->edges);
      if (edges == 0) {
        return std::nullopt;
      }
      const bool oneEdge = std::has_single_bit(edges);
      const auto across =
          oneEdge ? tileAcross(boxes, spacing, hit->tile, edges, m_cursor->x, m_cursor->y) : std::nullopt;
      return TiledEdgeHit{.view = view, .edges = edges, .across = across ? tiles[*across] : nullptr};
    };
    if (const ScratchpadManager* pad = m_server->scratchpadManager()) {
      if (Workspace* workspace = pad->visibleWorkspaceOn(output)) {
        if (workspace->tabs().tabAt(m_cursor->x, m_cursor->y)) {
          return std::nullopt;
        }
        if (const auto hit = hitWorkspace(workspace)) {
          return hit;
        }
      }
      // A modal scratchpad takes every press on its output, even where its backdrop draws nothing.
      if (pad->modalOn(output)) {
        return std::nullopt;
      }
    }
    return hitWorkspace(
        output != nullptr && output->workspaceGroup() != nullptr ? output->workspaceGroup()->active() : nullptr
    );
  }

  void Cursor::forgetView(const View* view) {
    if (m_lastTitleBarClick.view == view) {
      m_lastTitleBarClick = {};
    }
    if (m_titleBarWheelView == view) {
      m_titleBarWheelView = nullptr;
    }
    if (m_lastTiledEdgeClick.view == view) {
      m_lastTiledEdgeClick = {};
    }
    if (m_ssdButtonPress.view == view) {
      m_ssdButtonPress = {};
    }
    if (m_ssdHoverView == view) {
      m_ssdHoverView = nullptr;
    }
    if (m_hoverView == view) {
      m_hoverView = nullptr;
    }
    // A hidden tab leaves the lifted group. The dragged window keeps its place there until handleUnmap's resetMode()
    // puts the group back.
    if (auto* grab = std::get_if<MoveGrab>(&m_grab); grab != nullptr && grab->view != view) {
      std::erase(grab->tabGroup.tabs, view);
    }
    // Only the click pair sits outside the grab machinery: the deferred press
    // is a grab and handleUnmap's resetMode() drops it.
    if (m_lastModRightClick.view == view) {
      m_lastModRightClick = ModRightClick{};
    }
  }

  uint32_t Cursor::floatResizeEdges(View* view) const {
    if (view == nullptr || view->sceneTree() == nullptr) {
      return WLR_EDGE_RIGHT | WLR_EDGE_BOTTOM;
    }
    const wlr_box& geo = view->geometryBox();
    const wlr_fbox presented = view->fractionalPresentedBox();
    const int x = static_cast<int>(std::lround(presented.x)) + geo.x;
    const int y = static_cast<int>(std::lround(presented.y)) + geo.y;
    const wlr_box box{.x = x, .y = y, .width = geo.width, .height = geo.height};
    return resizeEdgesForPoint(box, m_cursor->x, m_cursor->y);
  }

  std::optional<Cursor::WindowDrag> Cursor::windowDragFor(uint32_t button) const {
    const uint32_t modifiers = m_server->keyboardModifiers() & ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2);
    // Mouse binds need a modifier, so plain motion skips the search.
    if (modifiers == 0) {
      return std::nullopt;
    }
    if (const Keybind* bind = m_server->matchMouseBind(button, modifiers)) {
      if (bind->action == KeybindAction::WindowMoveDrag) {
        return WindowDrag::Move;
      }
      if (bind->action == KeybindAction::WindowResizeDrag) {
        return WindowDrag::Resize;
      }
    }
    if ((modifiers & m_server->modKey()) == 0) {
      return std::nullopt;
    }
    if (button == BTN_LEFT) {
      return WindowDrag::Move;
    }
    return button == BTN_RIGHT ? std::optional{WindowDrag::Resize} : std::nullopt;
  }

  bool Cursor::resizeDragReady() const {
    constexpr std::array kBindableButtons{BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, BTN_SIDE, BTN_EXTRA};
    return std::ranges::any_of(kBindableButtons, [this](uint32_t button) {
      return windowDragFor(button) == WindowDrag::Resize;
    });
  }

  uint32_t Cursor::hoverResizeEdges(View* view) const {
    // Mod+right on an attached utility resizes the window it belongs to.
    if (view->attachedUtility()) {
      view = view->placementRoot();
    }
    return view->tiled() ? tiledResizeEdges(view, m_cursor->x, m_cursor->y) : floatResizeEdges(view);
  }

} // namespace umbriel
