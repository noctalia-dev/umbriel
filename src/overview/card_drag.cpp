#include "overview/card_drag.h"

#include "config/config.h"
#include "core/event_time.h"
#include "focus/focus_manager.h"
#include "layout/scrolling.h"
#include "overview/card.h"
#include "overview/filmstrip_navigation.h"
#include "overview/filmstrip_pointer.h"
#include "overview/hooks.h"
#include "overview/output_presentation.h"
#include "overview/preview_hits.h"
#include "overview/stage.h"
#include "overview/zoom.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/hint_rect.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace umbriel {

  CardDrag::CardDrag(
      OverviewStage& stage, FilmstripNavigation& navigation, const FilmstripPointer& pointer, FocusManager& focus,
      const OverviewHooks& hooks
  )
      : m_stage(stage), m_navigation(navigation), m_pointer(pointer), m_focus(focus), m_hooks(hooks) {}

  CardDrag::~CardDrag() = default;

  bool CardDrag::carries(const View* view) const { return m_card != nullptr && &m_card->view() == view; }

  bool CardDrag::edgeScrolls() const { return active() && !m_pointer.panning(); }

  // -: lifting and aiming

  void CardDrag::begin(OverviewCard& card, double lx, double ly) {
    View& view = card.view();
    m_navigation.cancel();
    m_hooks.pointer.dropWheelTravel();
    m_card = &card;
    m_x = lx;
    m_y = ly;
    m_grabX = lx - card.presentedBox().x;
    m_grabY = ly - card.presentedBox().y;
    card.hold(card.presentedBox().x, card.presentedBox().y);
    m_source = {.workspace = view.workspace()};
    clearDrop();

    if (Workspace* workspace = m_source.workspace; workspace != nullptr && view.placement().tiled()) {
      m_source.heights = captureColumnHeights(*workspace, view);
      // Lifted first, so the source position and width below are those of the group.
      m_tabGroup = liftTabGroup(*workspace, view);
      m_source.column = workspace->layout().columnOf(&view);
      m_source.row = workspace->layout().rowOf(&view);
      m_source.width = captureDropColumnWidth(*workspace, &view);
      if (m_source.column >= 0) {
        // Detach so the source row closes the gap live, exactly like a normal tile drag; the arrange lays that output's
        // cards out again.
        workspace->layoutDetach(&view, true);
      }
    }
    wlr_scene_node_reparent(card.node(), m_stage.tree());
    wlr_scene_node_raise_to_top(card.node());
    m_stage.layout(card.owner());
    m_hooks.pointer.cursorChanged();
  }

  void CardDrag::move(double lx, double ly) {
    m_x = lx;
    m_y = ly;
    m_card->hold(lx - m_grabX, ly - m_grabY);
    aim();
    followScroll();
  }

  void CardDrag::refreshTarget() {
    if (active() && !m_finishing) {
      move(m_x, m_y);
      // A preview can slide under a stationary pointer even within the same workspace's drop band.
      m_hooks.pointer.cardDragMoved();
    }
  }

  void CardDrag::aim() {
    m_stage.scheduleFrames();
    const View& view = m_card->view();
    clearDrop();
    if (const auto gap = rowGapAt(m_stage, m_x, m_y)) {
      m_gap = Gap{.group = gap->output->group(), .row = gap->row};
      showHint(*gap->output, gap->hint, gap->hint.height / 2);
      return;
    }

    const auto hit =
        rowAt(m_stage, m_x, m_y, view.placement().floating() ? RowReach::FloatingDrop : RowReach::TiledDrop);
    if (!hit) {
      hideHint();
      return;
    }
    Workspace& workspace = *hit->workspace;
    m_drop = {.workspace = &workspace};
    const auto metrics = hit->output->metrics(m_stage.zoom().scale());
    if (!metrics) {
      hideHint();
      return;
    }
    const double scroll = hit->output->scroll().current();
    if (view.placement().tiled()) {
      // Map the pointer out of the thumbnail and back into workspace world space.
      const wlr_fbox preview = metrics->presentationBox(scroll, hit->row);
      const double worldX = metrics->outputBox.x + (m_x - preview.x) / metrics->zoom;
      const double worldY = metrics->outputBox.y + (m_y - preview.y) / metrics->zoom;
      // The overview applies its own projection after target selection. Keep strip hints attached to content that is
      // outside the normal viewport but visible in the overview margin. Other layouts retain their normal usable-area
      // bounds.
      const bool scrolling = workspace.scrollingLayout() != nullptr;
      m_drop = computeDropTarget(
          workspace, worldX, worldY, &view,
          DropTargetOptions{
              .clipHintToUsable = !scrolling,
              .reserveScrollingViewportEdges = false,
              .endpointGapsOutsideColumns = scrolling,
          }
      );
    } else {
      m_drop = {
          .workspace = &workspace,
          .column = static_cast<int>(workspace.layout().columns().size()),
      };
    }
    const wlr_box& world = m_drop.hintBox;
    if (world.width <= 0 || world.height <= 0) {
      hideHint();
      return;
    }
    const double z = metrics->zoom;
    const wlr_box preview = metrics->previewBox(scroll, hit->row);
    const wlr_box mapped{
        .x = preview.x + static_cast<int>(std::lround((world.x - metrics->outputBox.x) * z)),
        .y = preview.y + static_cast<int>(std::lround((world.y - metrics->outputBox.y) * z)),
        .width = std::max(1, static_cast<int>(std::lround(world.width * z))),
        .height = std::max(1, static_cast<int>(std::lround(world.height * z))),
    };
    wlr_box visible{};
    if (wlr_box_intersection(&visible, &mapped, &metrics->outputBox)) {
      showHint(*hit->output, visible, static_cast<int>(std::lround(config().appearance.cornerRadius * z)));
    } else {
      hideHint();
    }
  }

  void CardDrag::showHint(OutputPresentation& output, const wlr_box& box, int radius) {
    if (box.width <= 0 || box.height <= 0) {
      hideHint();
      return;
    }
    if (m_hint == nullptr) {
      m_hint = std::make_unique<HintRect>(m_stage.scene().clock, m_stage.tree());
    }
    m_hint->show(&output.output(), box, radius);
    wlr_scene_node_raise_to_top(m_card->node());
  }

  void CardDrag::hideHint() {
    if (m_hint != nullptr) {
      m_hint->hideImmediate();
    }
  }

  void CardDrag::clearDrop() {
    m_drop = {};
    m_gap.reset();
  }

  void CardDrag::dropTargetGone(const View* view) {
    if (m_drop.view == view) {
      m_drop.view = nullptr;
      m_drop.edge = 0;
      hideHint();
    }
  }

  void CardDrag::forget(const View* view) {
    dropTargetGone(view);
    // A hidden window leaves the lifted group and the rows the tile goes back beside; the dragged window closing sends
    // the rest back where the group was.
    if (active() && !carries(view)) {
      std::erase(m_tabGroup.tabs, view);
      std::ranges::replace(m_source.heights.views, view, nullptr);
    }
  }

  void CardDrag::leave(const OutputPresentation& output) {
    if ((m_drop.workspace != nullptr && m_stage.on(m_drop.workspace) == &output)
        || (m_gap && m_gap->group->output() == &output.output())) {
      hideHint();
      clearDrop();
    }
    if (active() && &m_card->owner() == &output) {
      abandon(/*closing=*/false);
    }
  }

  void CardDrag::dropPrunedRow() {
    // end() and the edge-scroll timer both resolve the strip through the drop.
    if (m_drop.workspace != nullptr && !m_stage.holdsRow(m_drop.workspace)) {
      hideHint();
      m_drop = {};
    }
  }

  // -: scrolling under the card

  DesktopOutput* CardDrag::output() const {
    DesktopOutput* output = m_stage.scene().outputs.at(m_x, m_y);
    const OutputPresentation* presentation = m_stage.on(output);
    return presentation != nullptr && presentation->group() != nullptr ? output : nullptr;
  }

  Workspace* CardDrag::scrollWorkspace(const DesktopOutput& output) const {
    Workspace* row = m_drop.workspace;
    const OutputPresentation* presentation = m_stage.on(&output);
    const WorkspaceGroup* group = presentation != nullptr ? presentation->group() : nullptr;
    if (!edgeScrolls()
        || !m_stage.holdsRow(row)
        || group == nullptr
        || row->group() != group
        || row->scrollingLayout() == nullptr
        || row->scrollingVertical() != (group->workspaceAxis() == WorkspaceAxis::Horizontal)) {
      return nullptr;
    }
    // End bands extend drops only; gaps already take priority in the drop lookup
    // (tests/harness/checks/drag/overview_card_wheel.sh).
    const auto hit = rowAt(m_stage, m_x, m_y, RowReach::Strip);
    return hit && hit->workspace == row ? row : nullptr;
  }

  void CardDrag::claimAxis(bool vertical, DragScrollOwner owner) {
    DragScrollOwner& current = m_axisOwners[vertical ? 1 : 0];
    if (owner == DragScrollOwner::Wheel) {
      m_navigation.yieldToWheel(vertical, current == DragScrollOwner::Finger);
    }
    if (current != owner) {
      current = owner;
      if (!m_finishing) {
        m_hooks.pointer.cardDragMoved();
      }
    }
  }

  void CardDrag::scrollRows(OutputPresentation& output, double rows) {
    output.scrollTo(rows);
    m_stage.layout();
    refreshTarget();
  }

  void CardDrag::scrollStrip(Workspace& workspace, double position, bool interactive) {
    ScrollingLayout* strip = workspace.scrollingLayout();
    if (interactive) {
      strip->setInteractiveScroll(position);
    } else {
      strip->setScroll(position, strip->centeredRest());
    }
    workspace.markArrange(!interactive);
    refreshTarget();
  }

  // The touchpad scrolls whatever is under the card now, starting over when that changed.
  void CardDrag::followScroll() {
    if (!m_navigation.scrolling()) {
      return;
    }
    DesktopOutput* under = output();
    m_navigation.followDrag(under, under != nullptr ? scrollWorkspace(*under) : nullptr);
  }

  void CardDrag::scrollNotch(bool vertical, int sign) {
    const DesktopOutput* under = output();
    OutputPresentation* presentation = m_stage.on(under);
    if (presentation == nullptr) {
      return;
    }
    const WorkspaceGroup* group = presentation->group();
    if (vertical == (group->workspaceAxis() == WorkspaceAxis::Vertical)) {
      if (group->workspaceCount() == 0) {
        return;
      }
      // Count rapid notches from the pending destination, even before the next frame
      // (tests/harness/checks/drag/overview_card_wheel.sh).
      const double from = presentation->scroll().target();
      const double next = sign > 0 ? std::floor(from + 1e-6) + 1 : std::ceil(from - 1e-6) - 1;
      const double target = std::clamp(next, 0.0, static_cast<double>(group->workspaceCount() - 1));
      if (target != from && !m_stage.moveRows(*presentation, target)) {
        refreshTarget();
      }
      return;
    }
    Workspace* row = scrollWorkspace(*under);
    if (row == nullptr) {
      return;
    }
    const ScrollingLayout* strip = row->scrollingLayout();
    const int viewport = row->scrollViewportExtent();
    std::vector<double> stops;
    const auto& columns = strip->columns();
    for (size_t index = 0; index < columns.size(); ++index) {
      if (!columns[index].views.empty()) {
        const auto snaps = strip->snapScrolls(static_cast<int>(index), viewport);
        stops.insert(stops.end(), snaps.begin(), snaps.end());
      }
    }
    if (strip->centeredRest() && !stops.empty()) {
      const auto bounds = strip->scrollBounds(viewport);
      stops.insert(stops.end(), bounds.begin(), bounds.end());
    }
    // A wheel can take over elastic travel past the last snap.
    const auto [low, high] = strip->scrollBounds(viewport);
    const double next = std::clamp(DragNavigation::nextSnap(strip->scroll(), sign, stops), low, high);
    if (next != strip->scroll()) {
      scrollStrip(*row, next, false);
    }
  }

  bool CardDrag::canEdgeScrollRows(const DesktopOutput& output, double speedPxPerSec) const {
    const OutputPresentation* presentation = m_stage.on(&output);
    const WorkspaceGroup* group = presentation != nullptr ? presentation->group() : nullptr;
    if (speedPxPerSec == 0 || group == nullptr || group->workspaceCount() < 2) {
      return false;
    }
    const double current = presentation->scroll().current();
    return speedPxPerSec < 0 ? current > 0 : current < static_cast<double>(group->workspaceCount() - 1);
  }

  void CardDrag::edgeScrollRows(const DesktopOutput& output, double speedPxPerSec, uint32_t elapsedMsec) {
    OutputPresentation* presentation = m_stage.on(&output);
    const WorkspaceGroup* group = presentation != nullptr ? presentation->group() : nullptr;
    const auto metrics = group != nullptr ? presentation->metrics(m_stage.zoom().scale()) : std::nullopt;
    if (!metrics || elapsedMsec == 0 || metrics->rowStep() <= 0) {
      return;
    }
    // Neighbouring previews step one preview plus the gap along the workspace axis. The strip slides at speedPxPerSec
    // world px/s (visible at zoom in the overview); convert so the filmstrip's visible slide matches.
    const double rowsPerSec = speedPxPerSec * metrics->zoom / metrics->rowStep();
    const double current = presentation->scroll().current();
    const double next = std::clamp(
        current + rowsPerSec * static_cast<double>(elapsedMsec) / 1000.0, 0.0,
        static_cast<double>(group->workspaceCount() - 1)
    );
    if (next != current) {
      scrollRows(*presentation, next);
    }
  }

  void CardDrag::Stream::onDestroy(wl_listener* listener, void* /*data*/) {
    Stream* stream = nullptr;
    stream = wl_container_of(listener, stream, m_destroy);
    stream->drag->m_streams.remove_if([stream](const Stream& item) { return &item == stream; });
  }

  void CardDrag::trackStream(wlr_pointer* pointer, bool vertical) {
    auto it = std::ranges::find(m_streams, pointer, &Stream::pointer);
    if (it == m_streams.end()) {
      it = m_streams.emplace(it);
      it->drag = this;
      it->pointer = pointer;
      it->m_destroy.notify = Stream::onDestroy;
      wl_signal_add(&pointer->base.events.destroy, &it->m_destroy);
    }
    (vertical ? it->vertical : it->horizontal) = true;
  }

  bool CardDrag::consumeTail(wlr_pointer* pointer, bool vertical, bool stop) {
    const auto it = std::ranges::find(m_streams, pointer, &Stream::pointer);
    if (it == m_streams.end()) {
      return false;
    }
    const bool draining = it->draining;
    if (stop || draining) {
      (vertical ? it->vertical : it->horizontal) = !stop;
      if (!it->horizontal && !it->vertical) {
        m_streams.erase(it);
      }
    }
    return draining;
  }

  void CardDrag::finishScrolling(bool drop) {
    m_finishing = true;
    m_hooks.pointer.cardDragEnded();
    m_hooks.pointer.dropWheelTravel();
    if (drop) {
      m_navigation.frame();
    }
    // The release time, not the last scroll event's, bleeds the speed of fingers that came to rest before the drop.
    m_navigation.end(!drop, monotonicMsec(), NavigationSource::Scroll);
    for (Stream& stream : m_streams) {
      stream.draining = true;
    }
    m_axisOwners = {};
    if (drop) {
      move(m_x, m_y);
    }
    m_finishing = false;
  }

  // Edge scroll can leave a filmstrip between rows under a held card. Once the drag ends, every output's rows not
  // already headed to its active workspace move there.
  void CardDrag::settleRows() {
    for (const auto& output : m_stage.outputs()) {
      const WorkspaceGroup* group = output->group();
      if (group == nullptr || group->active() == nullptr) {
        continue;
      }
      const auto row = static_cast<double>(group->active()->index());
      if (std::abs(output->scroll().target() - row) >= 0.001) {
        m_stage.moveRows(*output, row);
      }
    }
  }

  // -: landing

  void CardDrag::abandon(bool closing) {
    View& view = m_card->view();
    if (!m_tabGroup.tabs.empty()) {
      landTabGroup(view, std::exchange(m_tabGroup, {}), closing);
    } else if (
        !closing
        && view.placement().tiled()
        && m_source.column >= 0
        && view.workspace() == m_source.workspace
        && m_source.workspace->layout().columnOf(&view) < 0
    ) {
      // Still the tile the drag lifted: back in its row, it goes wherever its workspace does.
      returnTile(*m_source.workspace, view, m_source.column, m_source.row, m_source.width, m_source.heights);
      restoreColumnHeights(*m_source.workspace, view, m_source.heights, /*animate=*/false);
      m_source.workspace->markArrange(false);
    }
    hideHint();
    finishScrolling(false);
    std::exchange(m_card, nullptr)->release();
    settleRows();
    m_source = {};
    clearDrop();
    m_hooks.pointer.cursorChanged();
  }

  void CardDrag::reset() {
    if (active()) {
      finishScrolling(false);
      std::exchange(m_card, nullptr)->release();
    }
    hideHint();
    m_source = {};
    clearDrop();
  }

  std::optional<wlr_fbox> CardDrag::worldBox(const Workspace& workspace, const wlr_fbox& released) const {
    const OutputPresentation* output = m_stage.on(&workspace);
    const auto metrics = output != nullptr ? output->metrics(m_stage.zoom().scale()) : std::nullopt;
    if (!metrics || metrics->zoom <= 0.0 || released.width <= 0.0 || released.height <= 0.0) {
      return std::nullopt;
    }
    const wlr_fbox preview = metrics->presentationBox(output->scroll().current(), workspace.index());
    return wlr_fbox{
        .x = metrics->outputBox.x + (released.x - preview.x) / metrics->zoom,
        .y = metrics->outputBox.y + (released.y - preview.y) / metrics->zoom,
        .width = std::max(1.0, released.width / metrics->zoom),
        .height = std::max(1.0, released.height / metrics->zoom),
    };
  }

  void CardDrag::end(bool drop, bool animate) {
    if (!active()) {
      return;
    }
    finishScrolling(drop);
    OverviewCard& card = *std::exchange(m_card, nullptr);
    card.release();
    View& view = card.view();
    const wlr_fbox released = card.presentedBox();
    const std::optional<Gap> gap = drop ? m_gap : std::nullopt;
    Workspace* target = drop ? m_drop.workspace : nullptr;
    DropTarget place = m_drop;
    const Source source = std::exchange(m_source, {});
    clearDrop();
    hideHint();
    m_hooks.pointer.cursorChanged();
    if (!view.mapped()) {
      settleRows();
      return;
    }

    if (gap) {
      target = gap->group->insertDynamicWorkspace(gap->row);
      place = {.workspace = target, .column = 0};
    }
    if (target != nullptr && target->layoutMode() == LayoutMode::Stacking && view.placement().tiled()) {
      view.placement().floatForStacking();
    }
    if (target != nullptr && view.placement().tiled()) {
      if (applyDrop(view, *target, place, source.width ? &*source.width : nullptr, animate)) {
        m_focus.focusView(&view, FocusReason::DragDrop);
      }
    } else if (target != nullptr && m_stage.on(target) != nullptr) {
      if (gap) {
        insertInto(view, *target, released, animate);
      } else {
        placeFloating(view, *target, released, animate);
      }
    } else if (source.workspace != nullptr && view.placement().tiled() && source.column >= 0) {
      // Cancelled or dropped on nothing: put the tile back where it came from.
      returnTile(*source.workspace, view, source.column, source.row, source.width, source.heights);
      if (animate) {
        source.workspace->markArrange(true);
      } else {
        source.workspace->arrange(false);
      }
    } else if (animate && view.placement().floating() && view.workspace() != nullptr) {
      putBack(view, released);
    }
    if (!m_tabGroup.tabs.empty()) {
      landTabGroup(view, std::exchange(m_tabGroup, {}), /*closing=*/false);
    }
    if (Workspace* landed = view.workspace()) {
      restoreColumnHeights(*landed, view, source.heights, animate);
      if (animate) {
        animateFromRelease(view, released);
      }
    }

    // The card moved rows and scene parents; rebuilding is cheaper to reason about than rebinding its surface listeners
    // in place.
    m_stage.rebuildCard(view);
    m_stage.layout();
    settleRows();
  }

  void CardDrag::insertInto(View& view, Workspace& target, const wlr_fbox& released, bool animate) {
    view.floatingGeometry().rememberPosition();
    if (view.workspace() != &target) {
      view.moveToWorkspace(&target);
    }
    if (view.placement().floating()) {
      view.floatingGeometry().restorePosition();
      const int targetX = view.motion().targetX();
      const int targetY = view.motion().targetY();
      if (const auto start = animate ? worldBox(target, released) : std::nullopt) {
        const wlr_box box = roundedPreviewBox(*start);
        view.motion().setPosition(box.x, box.y);
        view.motion().animateTo(targetX, targetY);
      }
      target.projection().sync(&view);
    }
    m_focus.focusView(&view, FocusReason::DragDrop);
  }

  void CardDrag::placeFloating(View& view, Workspace& target, const wlr_fbox& released, bool animate) {
    const OutputPresentation& output = *m_stage.on(&target);
    const auto metrics = output.metrics(m_stage.zoom().scale());
    if (!metrics) {
      return;
    }
    // Map the card origin back out of the thumbnail.
    const wlr_box box = roundedPreviewBox(released);
    const wlr_box preview = metrics->previewBox(output.scroll().current(), target.index());
    const int x = metrics->outputBox.x + static_cast<int>(std::lround((box.x - preview.x) / metrics->zoom));
    const int y = metrics->outputBox.y + static_cast<int>(std::lround((box.y - preview.y) / metrics->zoom));
    if (view.workspace() != &target) {
      view.moveToWorkspace(&target);
      target.exitFullscreenForIncomingView(&view);
    }
    if (view.placement().floating()) {
      const FloatingPoint origin =
          view.floatingGeometry().grabbableOrigin({x, y}, view.floatingGeometry().usableArea());
      if (animate && (origin.x != x || origin.y != y)) {
        view.motion().setPosition(x, y);
        view.motion().animateTo(origin.x, origin.y);
      } else {
        view.motion().setPosition(origin.x, origin.y);
      }
      view.floatingGeometry().rememberPosition();
    }
    // Cards are laid out from the presented box, which setPosition does not refresh.
    target.projection().sync(&view);
  }

  void CardDrag::putBack(View& view, const wlr_fbox& released) const {
    const auto start = worldBox(*view.workspace(), released);
    if (!start) {
      return;
    }
    const wlr_box box = roundedPreviewBox(*start);
    const int x = view.motion().targetX();
    const int y = view.motion().targetY();
    view.motion().setPosition(box.x, box.y);
    view.motion().animateTo(x, y);
    view.workspace()->projection().sync(&view);
  }

  void CardDrag::animateFromRelease(View& view, const wlr_fbox& released) const {
    const Workspace& workspace = *view.workspace();
    const auto& animation = config().animation;
    if (!animation.enabled
        || !animation.windowsMove.enabled
        || animation.windowsMove.durationMs <= 0
        || !view.placement().tiled()
        || workspace.layout().columnOf(&view) < 0) {
      return;
    }
    // Seed the tiled motion from where the card was actually released rather than its old pre-drag slot.
    if (const auto start = worldBox(workspace, released)) {
      view.presentation().presentTiledBox(*start);
      view.presentation().apply(roundedPreviewBox(*start));
    }
  }

} // namespace umbriel
