#include "overview/filmstrip_navigation.h"

#include "config/config.h"
#include "focus/focus_manager.h"
#include "layout/scrolling.h"
#include "overview/card_drag.h"
#include "overview/filmstrip_pointer.h"
#include "overview/output_presentation.h"
#include "overview/preview_hits.h"
#include "overview/stage.h"
#include "overview/zoom.h"
#include "scene/desktop_outputs.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace umbriel {

  FilmstripNavigation::FilmstripNavigation(
      OverviewStage& stage, CardDrag& drag, const FilmstripPointer& pointer, FocusManager& focus,
      const WindowSearch& search
  )
      : m_stage(stage), m_drag(drag), m_buttons(pointer), m_focus(focus), m_search(search) {
    m_deviceDestroy.notify = onDeviceDestroyed;
  }

  FilmstripNavigation::~FilmstripNavigation() {
    if (m_pointer != nullptr) {
      wl_list_remove(&m_deviceDestroy.link);
    }
  }

  void FilmstripNavigation::onDeviceDestroyed(wl_listener* listener, void* /*data*/) {
    FilmstripNavigation* self = nullptr;
    self = wl_container_of(listener, self, m_deviceDestroy);
    self->cancel();
  }

  Workspace* FilmstripNavigation::row() const {
    const OutputPresentation* output = m_stage.on(m_output);
    const WorkspaceGroup* group = output != nullptr ? output->group() : nullptr;
    for (size_t index = 0; group != nullptr && index < group->workspaceCount(); ++index) {
      if (group->workspaceAt(index) == m_workspace) {
        return m_workspace;
      }
    }
    return nullptr;
  }

  WorkspaceAxis FilmstripNavigation::axisOf(const DesktopOutput& output) const {
    const OutputPresentation* presentation = m_stage.on(&output);
    const WorkspaceGroup* group = presentation != nullptr ? presentation->group() : nullptr;
    return group != nullptr ? group->workspaceAxis() : WorkspaceAxis::Vertical;
  }

  bool FilmstripNavigation::alongRows() const {
    return (m_travel.axis() == OverviewNavigation::Axis::Horizontal) == m_horizontalRows;
  }

  void FilmstripNavigation::leave(const DesktopOutput* output) {
    if (on(output)) {
      m_output = nullptr;
      cancel();
    }
  }

  void FilmstripNavigation::begin(wlr_pointer* pointer, NavigationSource source, double lx, double ly) {
    // A held card drag may still scroll: the touchpad finger stream must not be swallowed by the hold.
    const bool dragScroll = m_drag.active() && source == NavigationSource::Scroll;
    if (m_stage.spread() != nullptr || m_buttons.panning() || (m_drag.active() && !dragScroll)) {
      return;
    }
    cancel();
    OutputPresentation* output = m_stage.on(m_stage.scene().outputs.at(lx, ly));
    const WorkspaceGroup* group = output != nullptr ? output->group() : nullptr;
    if (!m_stage.zoom().open() || pointer == nullptr || group == nullptr) {
      return;
    }
    m_output = &output->output();
    m_horizontalRows = group->workspaceAxis() == WorkspaceAxis::Horizontal;
    if (dragScroll) {
      m_workspace = m_drag.scrollWorkspace(*m_output);
    } else {
      const auto hit = rowAt(m_stage, lx, ly, RowReach::Strip);
      m_workspace = hit && hit->output == output ? hit->workspace : group->active();
    }
    m_pointer = pointer;
    wl_signal_add(&pointer->base.events.destroy, &m_deviceDestroy);
    m_source = source;
    m_travel.reset();
    m_started = false;
  }

  void FilmstripNavigation::update(double dx, double dy, uint32_t timeMsec) {
    if (m_output == nullptr || !m_stage.zoom().open()) {
      return;
    }
    m_travel.update(dx, dy, timeMsec);
    if (m_travel.axis() == OverviewNavigation::Axis::Pending) {
      return;
    }
    if (m_drag.active()) {
      m_drag.claimAxis(m_travel.axis() == OverviewNavigation::Axis::Vertical, DragScrollOwner::Finger);
    }
    const OutputPresentation* output = m_stage.on(m_output);
    if (output == nullptr || output->group() == nullptr || output->group()->active() == nullptr) {
      cancel();
      return;
    }
    if (alongRows()) {
      updateRows();
    } else if (Workspace* workspace = row(); workspace != nullptr && workspace->scrollingLayout() != nullptr) {
      updateStrip(*workspace);
    }
  }

  void FilmstripNavigation::updateRows() {
    OutputPresentation& output = *m_stage.on(m_output);
    const auto& overview = config().overview;
    if (!m_started) {
      m_started = true;
      m_start = output.scroll().current();
      m_scale = OverviewNavigation::travelScale(
          1.0, OverviewZoom::settled(),
          m_horizontalRows ? overview.scrollFactorHorizontal : overview.scrollFactorVertical,
          OverviewNavigation::travelFor(m_source).workspace
      );
    }
    const auto last = static_cast<double>(output.group()->workspaceCount() - 1);
    // Scrolling the rows also stops any settle still running on this output; row animations elsewhere and the zoom
    // continue.
    const double rows = GesturePhysics::rubberBand(position(), 0.0, last, GesturePhysics::kOverscrollLimit);
    if (m_drag.active()) {
      m_drag.scrollRows(output, rows);
    } else {
      output.scrollTo(rows);
      m_stage.layout();
    }
  }

  void FilmstripNavigation::updateStrip(Workspace& workspace) {
    ScrollingLayout& strip = *workspace.scrollingLayout();
    const auto& overview = config().overview;
    const int extent = workspace.scrollViewportExtent();
    const auto viewport = static_cast<double>(extent);
    if (!m_started) {
      m_started = true;
      m_start = strip.scroll();
      m_centered = strip.centeredRest();
      m_scale = OverviewNavigation::travelScale(
          viewport, OverviewZoom::settled(),
          m_horizontalRows ? overview.scrollFactorVertical : overview.scrollFactorHorizontal,
          OverviewNavigation::travelFor(m_source).viewport
      );
    }
    // Centering an edge column parks the strip past the last column, so the band opens onto the scroll the gesture
    // started from: the fingers bring the strip back in, not the pan's first frame.
    const double scroll = GesturePhysics::rubberBand(
        position(), std::min(0.0, m_start), std::max(static_cast<double>(strip.maxScroll(extent)), m_start),
        viewport * GesturePhysics::kOverscrollLimit
    );
    if (m_drag.active()) {
      m_drag.scrollStrip(workspace, scroll, true);
    } else {
      strip.setInteractiveScroll(scroll);
      workspace.markArrange(false);
    }
  }

  void FilmstripNavigation::end(bool cancelled, uint32_t timeMsec, NavigationSource source) {
    if (source != m_source) {
      return;
    }
    Workspace* workspace = row();
    DesktopOutput* output = m_output;
    // Clear the gesture before selecting or focusing below: both come back as a workspace or focus change, which
    // cancels the navigation on this output.
    m_output = nullptr;
    m_workspace = nullptr;
    if (m_pointer != nullptr) {
      wl_list_remove(&m_deviceDestroy.link);
      m_pointer = nullptr;
    }
    m_scrollDx = m_scrollDy = 0;
    m_stopX = m_stopY = false;
    if (m_drag.active() && m_travel.axis() != OverviewNavigation::Axis::Pending) {
      m_drag.claimAxis(m_travel.axis() == OverviewNavigation::Axis::Vertical, DragScrollOwner::Idle);
    }
    const bool started = m_started;
    m_started = false;
    if (!started || output == nullptr) {
      return;
    }

    ScrollingLayout* strip = workspace != nullptr ? workspace->scrollingLayout() : nullptr;
    if (!m_stage.zoom().open()) {
      if (!alongRows() && strip != nullptr && strip->settleScroll()) {
        workspace->markArrange(false);
      }
      return;
    }
    if (!cancelled) {
      m_travel.update(0, 0, timeMsec);
    }
    if (alongRows()) {
      endRows(*output, cancelled);
    } else if (strip != nullptr) {
      endStrip(*workspace, cancelled);
    }
  }

  void FilmstripNavigation::endRows(DesktopOutput& output, bool cancelled) {
    OutputPresentation* presentation = m_stage.on(&output);
    WorkspaceGroup* group = presentation != nullptr ? presentation->group() : nullptr;
    if (group == nullptr || group->active() == nullptr) {
      return;
    }
    if (m_drag.active() && cancelled) {
      m_drag.scrollRows(*presentation, m_start);
      return;
    }
    const auto active = static_cast<int>(group->active()->index());
    const auto last = static_cast<double>(group->workspaceCount() - 1);
    const double projected = m_start + m_travel.projectedPosition() * m_scale;
    const int target = cancelled ? active : GesturePhysics::stepTarget(projected, 0, static_cast<int>(last));
    // Rubber-banded travel moves the filmstrip slower than the fingers, so the release carries the visible speed.
    const double velocity = cancelled ? 0.0
                                      : m_travel.velocity()
            * m_scale
            * GesturePhysics::rubberBandDerivative(position(), 0.0, last, GesturePhysics::kOverscrollLimit);
    // A held card shares the release animation. Only the drop can activate its destination.
    if (!m_drag.active() && target != active) {
      group->select(group->workspaceAt(static_cast<size_t>(target)));
      presentation = m_stage.on(&output);
    }
    if (presentation != nullptr && !m_stage.moveRows(*presentation, static_cast<double>(target), velocity)) {
      m_drag.refreshTarget();
    }
  }

  void FilmstripNavigation::endStrip(Workspace& workspace, bool cancelled) {
    ScrollingLayout& strip = *workspace.scrollingLayout();
    const int viewport = workspace.scrollViewportExtent();
    const auto maximum = static_cast<double>(strip.maxScroll(viewport));
    if (cancelled) {
      // Cancellation restores the original rest, including a centered end column.
      strip.setScroll(m_centered ? m_start : std::clamp(m_start, 0.0, maximum), m_centered);
      workspace.markArrange(true);
      m_drag.refreshTarget();
      return;
    }
    const double projected = m_start + m_travel.projectedPosition() * m_scale;
    double bestDistance = std::numeric_limits<double>::max();
    double bestPosition = std::clamp(projected, 0.0, maximum);
    int bestColumn = -1;
    const auto count = static_cast<int>(strip.columns().size());
    for (int column = 0; column < count; ++column) {
      if (strip.columns()[static_cast<size_t>(column)].views.empty()) {
        continue;
      }
      for (const double snap : strip.snapScrolls(column, viewport)) {
        const double distance = std::abs(snap - projected);
        if (distance < bestDistance) {
          bestDistance = distance;
          bestPosition = snap;
          bestColumn = column;
        }
      }
    }
    if (m_drag.active()) {
      m_drag.scrollStrip(workspace, bestPosition, false);
      return;
    }
    // Match normal strip navigation: focus the outermost fully visible column in the travel direction, retaining the
    // selected card within that column.
    const int direction = projected >= strip.scroll() ? 1 : -1;
    for (int index = bestColumn + direction; bestColumn >= 0 && index >= 0 && index < count; index += direction) {
      const double x = strip.columnX(index, viewport);
      const double width = strip.columnWidth(index, viewport);
      if (x < bestPosition || x + width > bestPosition + viewport) {
        break;
      }
      bestColumn = index;
    }
    View* target = workspace.focusedView();
    const bool focusMoved = bestColumn >= 0 && (target == nullptr || strip.columnOf(target) != bestColumn);
    if (focusMoved) {
      // A tab group is entered on the tab it shows, as a directional focus move enters it.
      target = columnEntry(strip.columns()[static_cast<size_t>(bestColumn)]);
    }
    strip.setScroll(bestPosition);
    if (target != nullptr) {
      focusTarget(workspace, *target);
    }
    // The pan chose the column, so the centering policy says where it rests. A pan back on the focused column has no
    // side to derive, so the last focus move's pair is judged instead.
    if (focusMoved) {
      workspace.activateFocusedColumn();
    } else {
      workspace.reevaluateFocusedColumn();
    }
    workspace.markArrange(true);
  }

  // Does not activate a different workspace merely because its preview was panned. Its selected card receives focus if
  // the user enters that row.
  void FilmstripNavigation::focusTarget(Workspace& workspace, View& target) {
    if (workspace.active()) {
      m_focus.focusView(&target, FocusReason::Gesture);
      return;
    }
    workspace.setFocusedView(&target);
    if (OutputPresentation* output = m_stage.on(&workspace)) {
      m_stage.restack(*output);
    }
  }

  // -: finger scrolling

  void FilmstripNavigation::axis(
      wlr_pointer* pointer, bool vertical, double delta, uint32_t timeMsec, double lx, double ly
  ) {
    // A three-finger swipe owns the overview until it ends; finger scrolling cannot arrive during one anyway.
    if (m_pointer != nullptr && m_source != NavigationSource::Scroll) {
      return;
    }
    if (pointer != m_pointer) {
      if (delta == 0) {
        return;
      }
      begin(pointer, NavigationSource::Scroll, lx, ly);
    }
    if (m_pointer == nullptr) {
      return;
    }
    if (m_drag.active() && delta != 0) {
      m_drag.trackStream(pointer, vertical);
    }
    if (vertical) {
      m_scrollDy += delta;
      m_stopY = delta == 0;
    } else {
      m_scrollDx += delta;
      m_stopX = delta == 0;
    }
    m_scrollTime = timeMsec;
  }

  void FilmstripNavigation::frame() {
    if (!scrolling()) {
      return;
    }
    if (m_scrollDx != 0 || m_scrollDy != 0) {
      update(m_scrollDx, m_scrollDy, m_scrollTime);
    }
    const auto axis = m_travel.axis();
    const bool stop = axis == OverviewNavigation::Axis::Horizontal ? m_stopX
        : axis == OverviewNavigation::Axis::Vertical               ? m_stopY
                                                                   : m_stopX || m_stopY;
    m_scrollDx = m_scrollDy = 0;
    m_stopX = m_stopY = false;
    if (stop) {
      end(false, m_scrollTime, NavigationSource::Scroll);
    }
  }

  void FilmstripNavigation::yieldToWheel(bool vertical, bool fingerOwned) {
    (vertical ? m_scrollDy : m_scrollDx) = 0;
    if (fingerOwned || m_travel.axis() == OverviewNavigation::Axis::Pending) {
      m_started = false;
      m_travel.reset();
    }
  }

  void FilmstripNavigation::followDrag(DesktopOutput* output, Workspace* row) {
    const bool horizontal = output != nullptr && axisOf(*output) == WorkspaceAxis::Horizontal;
    const auto axis = m_travel.axis();
    const bool rows = axis != OverviewNavigation::Axis::Pending && alongRows();
    if (output == m_output && horizontal == m_horizontalRows && (rows || row == m_workspace)) {
      return;
    }
    if (m_started && !rows) {
      if (Workspace* left = this->row(); left != nullptr && left->scrollingLayout() != nullptr) {
        ScrollingLayout& strip = *left->scrollingLayout();
        const auto maximum = static_cast<double>(strip.maxScroll(left->scrollViewportExtent()));
        const bool centered = m_centered && (strip.scroll() < 0 || strip.scroll() > maximum);
        strip.setScroll(centered ? m_start : std::clamp(strip.scroll(), 0.0, maximum), centered);
        left->markArrange(false);
      }
    }
    if (axis != OverviewNavigation::Axis::Pending) {
      m_drag.claimAxis(axis == OverviewNavigation::Axis::Vertical, DragScrollOwner::Idle);
    }
    m_output = output;
    m_workspace = row;
    m_horizontalRows = horizontal;
    m_started = false;
    m_travel.reset();
    m_scrollDx = m_scrollDy = 0;
  }

  // -: steps

  View* FilmstripNavigation::windowTowards(Workspace& workspace, bool horizontal, int sign) const {
    return umbriel::windowTowards(workspace, directionOf(horizontal, sign), m_search);
  }

  void FilmstripNavigation::selectRelative(int delta, DesktopOutput* output) {
    if (m_stage.spread() != nullptr || !m_stage.zoom().open()) {
      return;
    }
    const OutputPresentation* presentation =
        m_stage.on(output != nullptr ? output : m_stage.scene().outputs.preferred());
    WorkspaceGroup* group = presentation != nullptr ? presentation->group() : nullptr;
    if (group == nullptr || group->active() == nullptr) {
      return;
    }
    const int index = static_cast<int>(group->active()->index()) + delta;
    if (index >= 0 && index < static_cast<int>(group->workspaceCount())) {
      // The selection comes back as a workspace change, which animates the filmstrip onto the new row.
      group->select(group->workspaceAt(static_cast<size_t>(index)));
    }
  }

  void FilmstripNavigation::step(bool vertical, int sign, double lx, double ly) {
    if (m_drag.active()) {
      if (m_stage.zoom().open() && !m_buttons.panning()) {
        m_drag.claimAxis(vertical, DragScrollOwner::Wheel);
        m_drag.scrollNotch(vertical, sign);
        m_drag.claimAxis(vertical, DragScrollOwner::Idle);
      }
      return;
    }
    cancel();
    if (!m_stage.zoom().open()) {
      return;
    }
    DesktopOutput* output = m_stage.scene().outputs.at(lx, ly);
    const bool horizontalRows = output != nullptr && axisOf(*output) == WorkspaceAxis::Horizontal;
    // Wheel input commits discrete targets on its physical axis, unlike continuous touchpad navigation.
    if (vertical != horizontalRows) {
      selectRelative(sign, output);
      return;
    }
    const auto hit = rowAt(m_stage, lx, ly, RowReach::Strip);
    ScrollingLayout* strip = hit ? hit->workspace->scrollingLayout() : nullptr;
    if (strip == nullptr) {
      return;
    }
    Workspace& workspace = *hit->workspace;
    View* target = windowTowards(workspace, !vertical, sign);
    if (target == nullptr) {
      return;
    }
    m_stage.badges().clearTyped();
    focusTarget(workspace, *target);
    const int column = strip->columnOf(target);
    if (column >= 0) {
      workspace.activateFocusedColumn();
      strip->snapVisible(column, workspace.scrollViewportExtent());
      workspace.markArrange(true);
    }
  }

} // namespace umbriel
