#include "overview/drag_navigation.h"

#include "layout/scrolling.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "workspace/workspace.h"

extern "C" {
#include <wlr/types/wlr_pointer.h>
}
#include <algorithm>

namespace umbriel {

  Workspace* Overview::dragScrollWorkspace(DesktopOutput& output) const {
    Workspace* row = m_drop.workspace;
    const auto* group = groupOn(&output);
    if (!cardDragging()
        || pointerScrollPressed()
        || !workspaceRowAlive(row)
        || group == nullptr
        || row->group() != group
        || row->scrollingLayout() == nullptr
        || row->scrollingVertical() != (group->workspaceAxis() == WorkspaceAxis::Horizontal)) {
      return nullptr;
    }
    // End bands extend drops only; gaps already take priority in the drop lookup
    // (tests/harness/checks/drag/overview_card_wheel.sh).
    return workspaceAtPoint(m_dragPointerX, m_dragPointerY, nullptr, nullptr, true, false) == row ? row : nullptr;
  }

  void Overview::panDragRows(DesktopOutput& output, double rows) {
    if (auto* state = stateFor(&output)) {
      state->rowScroll.snap(rows);
      applyProgress();
      refreshDragTarget();
    }
  }

  void Overview::panDragStrip(Workspace& workspace, double position, bool interactiveScroll) {
    auto* strip = workspace.scrollingLayout();
    if (interactiveScroll) {
      strip->setInteractiveScroll(position);
    } else {
      strip->setScroll(position, strip->centeredRest());
    }
    workspace.markArrange(!interactiveScroll);
    refreshDragTarget();
  }

  void Overview::DragStream::onDestroy(wl_listener* listener, void* /*data*/) {
    DragStream* stream;
    stream = wl_container_of(listener, stream, m_destroy);
    stream->handleDestroy();
  }

  void Overview::DragStream::handleDestroy() {
    overview->m_dragStreams.remove_if([this](const DragStream& item) { return &item == this; });
  }

  // A button release or cancel can precede the last finger delta; follow the physical stream
  // through its axis stops even across overview close/reopen
  // (tests/harness/checks/drag/overview_card_release_mid_axis.sh, overview_card_scroll_cancel.sh).
  void Overview::trackDragAxis(wlr_pointer* pointer, bool vertical) {
    auto it = std::ranges::find(m_dragStreams, pointer, &DragStream::pointer);
    if (it == m_dragStreams.end()) {
      it = m_dragStreams.emplace(it);
      it->overview = this;
      it->pointer = pointer;
      it->m_destroy.notify = DragStream::onDestroy;
      wl_signal_add(&pointer->base.events.destroy, &it->m_destroy);
    }
    (vertical ? it->vertical : it->horizontal) = true;
  }

  bool Overview::consumeDragTail(wlr_pointer* pointer, bool vertical, bool stop) {
    auto it = std::ranges::find(m_dragStreams, pointer, &DragStream::pointer);
    if (it == m_dragStreams.end()) {
      return false;
    }
    const bool draining = it->draining;
    if (stop || draining) {
      (vertical ? it->vertical : it->horizontal) = !stop;
      if (!it->horizontal && !it->vertical) {
        m_dragStreams.erase(it);
      }
    }
    return draining;
  }

  void Overview::retargetDragScroll() {
    if (m_navigationPointer == nullptr || m_navigationSource != NavigationSource::Scroll) {
      return;
    }
    DesktopOutput* output = dragOutput();
    Workspace* row = output != nullptr ? dragScrollWorkspace(*output) : nullptr;
    const bool horizontal = output != nullptr && groupOn(output)->workspaceAxis() == WorkspaceAxis::Horizontal;
    const auto axis = m_navigation.axis();
    const bool rows = axis != OverviewNavigation::Axis::Pending
        && (axis == OverviewNavigation::Axis::Horizontal) == m_navigationHorizontalWorkspaces;
    if (output == m_navigationOutput
        && horizontal == m_navigationHorizontalWorkspaces
        && (rows || row == m_navigationWorkspace)) {
      return;
    }
    if (m_navigationStarted && !rows) {
      if (Workspace* old = navigationWorkspace(); old != nullptr && old->scrollingLayout() != nullptr) {
        auto* strip = old->scrollingLayout();
        const auto maximum = static_cast<double>(strip->maxScroll(old->scrollViewportExtent()));
        const bool centered = m_navigationCentered && (strip->scroll() < 0 || strip->scroll() > maximum);
        strip->setScroll(centered ? m_navigationStart : std::clamp(strip->scroll(), 0.0, maximum), centered);
        old->markArrange(false);
      }
    }
    if (axis != OverviewNavigation::Axis::Pending) {
      claimDragAxis(axis == OverviewNavigation::Axis::Vertical, DragScrollOwner::Idle);
    }
    m_navigationOutput = output;
    m_navigationWorkspace = row;
    m_navigationHorizontalWorkspaces = horizontal;
    m_navigationStarted = false;
    m_navigation.reset();
    m_scrollDx = m_scrollDy = 0;
  }

  void Overview::panDragNotch(bool vertical, int sign) {
    DesktopOutput* output = dragOutput();
    OutputState* state = stateFor(output);
    if (output == nullptr || state == nullptr) {
      return;
    }
    auto* group = groupOn(output);
    if (vertical == (group->workspaceAxis() == WorkspaceAxis::Vertical)) {
      // Count rapid notches from the pending destination, even before the next frame
      // (tests/harness/checks/drag/overview_card_wheel.sh).
      const double from = state->rowScroll.target();
      const double next = sign > 0 ? std::floor(from + 1e-6) + 1 : std::ceil(from - 1e-6) - 1;
      if (group->workspaceCount() == 0) {
        return;
      }
      const double target = std::clamp(next, 0.0, static_cast<double>(group->workspaceCount() - 1));
      if (target != from) {
        animateRow(*state, target);
      }
      return;
    }
    Workspace* row = dragScrollWorkspace(*output);
    if (row == nullptr) {
      return;
    }
    auto* strip = row->scrollingLayout();
    const int viewport = row->scrollViewportExtent();
    std::vector<double> stops;
    const auto& columns = strip->columns();
    for (size_t i = 0; i < columns.size(); ++i) {
      if (!columns[i].views.empty()) {
        const auto snaps = strip->snapScrolls(static_cast<int>(i), viewport);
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
      panDragStrip(*row, next, false);
    }
  }
} // namespace umbriel
