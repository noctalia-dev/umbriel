#include "layout/master.h"

#include "config/layout.h"
#include "layout/master_resize.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

extern "C" {
#include <wlr/util/box.h>
#include <wlr/util/edges.h>
}

namespace umbriel {

  namespace {

    struct MasterSnapshot final : LayoutSnapshot {
      struct Row {
        LayoutMemberId member = 0;
        double weight = 1.0;
      };
      struct SavedArea {
        std::vector<Row> rows;
        TabState tabs;
      };

      LayoutMode mode() const override { return LayoutMode::Master; }
      size_t memberCount() const override { return members; }

      SavedArea master;
      SavedArea stack;
      SavedArea secondStack;
      size_t members = 0;
      double masterFraction = -1.0;
    };

    MasterSnapshot::SavedArea saveArea(const MasterArea& area, std::vector<LayoutMember>& members) {
      MasterSnapshot::SavedArea saved{.rows = {}, .tabs = area.tabs};
      saved.rows.reserve(area.views.size());
      for (size_t row = 0; row < area.views.size(); ++row) {
        const auto id = static_cast<LayoutMemberId>(members.size());
        members.push_back({.id = id, .view = area.views[row]});
        saved.rows.push_back({.member = id, .weight = area.weights[row]});
      }
      return saved;
    }

    MasterArea restoredArea(const MasterSnapshot::SavedArea& saved, const std::vector<View*>& resolved) {
      MasterArea area{.views = {}, .weights = {}, .tabs = saved.tabs};
      for (size_t index = 0; index < saved.rows.size(); ++index) {
        View* view = resolved[static_cast<size_t>(saved.rows[index].member)];
        if (view != nullptr) {
          area.views.push_back(view);
          area.weights.push_back(saved.rows[index].weight);
        } else {
          // A member that did not come back leaves its row the way a close does.
          area.tabs.rowErased(area.views.size(), area.views.size() + (saved.rows.size() - index - 1));
        }
      }
      return area;
    }

  } // namespace

  double MasterStackLayout::masterFrac() const {
    const double fraction =
        m_masterFrac >= 0.0 ? m_masterFrac : (m_config != nullptr ? m_config->master.defaultWidthFraction : 0.55);
    return std::clamp(fraction, 0.1, 0.9);
  }

  MasterRules MasterStackLayout::rules() const {
    if (m_config == nullptr) {
      return {};
    }
    return {
        .position = m_config->master.position,
        .newBecomesMaster = m_config->master.newBecomesMaster,
        .newOnTop = m_config->master.newOnTop,
        .newTabPosition = m_config->tabs.newTabPosition,
        .initialTabs = initialTabState(),
    };
  }

  MasterGeometry MasterStackLayout::geometry(const wlr_box& usable) const {
    return {
        .content = contentArea(usable),
        .gap = m_config != nullptr ? m_config->totalGap : 0,
        .fraction = masterFrac(),
        .position = rules().position,
    };
  }

  std::vector<LayoutTarget> MasterStackLayout::visibleTargets() const {
    std::vector<LayoutTarget> visible;
    visible.reserve(m_targets.size());
    for (const LayoutTarget& target : m_targets) {
      const MasterArea* area = m_areas.holding(target.view);
      const std::optional<size_t> shown = area != nullptr ? area->shownTab() : std::nullopt;
      if (!shown || area->views[*shown] == target.view) {
        visible.push_back(target);
      }
    }
    return visible;
  }

  bool MasterStackLayout::setTabbed(const View* view, bool tabbed) {
    MasterArea* area = m_areas.holding(view);
    if (area == nullptr) {
      return false;
    }
    // An area shows its rows as tabs as a whole, so the view it shows is the one tabbing it.
    area->tabs.select(static_cast<size_t>(area->rowOf(view)), area->views.size());
    if (!area->tabs.setTabbed(tabbed, area->views.size())) {
      return false;
    }
    rebuildColumns();
    return true;
  }

  bool MasterStackLayout::insertTab(View* view, int column, int row, const View* member) {
    const MasterArea* area = m_areas.occupied(column, rules());
    if (view == nullptr
        || area == nullptr
        || !area->tabs.tabbed()
        || m_areas.holding(member) != area
        || row < 0
        || static_cast<size_t>(row) > area->views.size()) {
      return false;
    }
    insertViewIntoColumn(view, column, row);
    return true;
  }

  bool MasterStackLayout::moveTab(const View* view, int direction) {
    MasterArea* area = m_areas.holding(view);
    if (area == nullptr || !area->tabs.tabbed() || (direction != -1 && direction != 1)) {
      return false;
    }
    const int row = area->rowOf(view);
    const int target = row + direction;
    if (target < 0 || target >= static_cast<int>(area->views.size())) {
      return false;
    }
    area->swapRows(static_cast<size_t>(row), static_cast<size_t>(target));
    rebuildColumns();
    return true;
  }

  bool MasterStackLayout::setTabBar(const View* view, std::optional<bool> shown) {
    MasterArea* area = m_areas.holding(view);
    if (area == nullptr || !area->tabs.tabbed() || m_config == nullptr) {
      return false;
    }
    const bool current = tabBarShown(*m_config, area->views.size(), area->tabs.bar());
    const bool target = shown.value_or(!current);
    area->tabs.setBar(target);
    rebuildColumns();
    return target != current;
  }

  bool MasterStackLayout::selectTab(const View* view) {
    MasterArea* area = m_areas.holding(view);
    if (area == nullptr || !area->tabs.select(static_cast<size_t>(area->rowOf(view)), area->views.size())) {
      return false;
    }
    // Selecting a tab moves no box, so the arranged targets stay valid for directional focus.
    const bool stale = m_geometryStale;
    rebuildColumns();
    m_geometryStale = stale;
    return area->tabs.tabbed();
  }

  int MasterStackLayout::columnOf(const View* view) const { return columnHolding(m_columns, view); }

  int MasterStackLayout::rowOf(const View* view) const {
    const MasterArea* area = m_areas.holding(view);
    return area != nullptr ? area->rowOf(view) : -1;
  }

  LayoutCapture MasterStackLayout::captureState() const {
    auto snapshot = std::make_shared<MasterSnapshot>();
    LayoutCapture capture{.snapshot = snapshot, .members = {}};
    snapshot->master = saveArea(m_areas.master(), capture.members);
    snapshot->stack = saveArea(m_areas.stack(), capture.members);
    snapshot->secondStack = saveArea(m_areas.secondStack(), capture.members);
    snapshot->members = capture.members.size();
    snapshot->masterFraction = m_masterFrac;
    saveMaximized(*snapshot, capture.members);
    return capture;
  }

  bool MasterStackLayout::restoreState(const LayoutSnapshot& base, std::span<const LayoutMember> members) {
    const auto* snapshot = dynamic_cast<const MasterSnapshot*>(&base);
    if (snapshot == nullptr || !m_areas.empty()) {
      return false;
    }
    const std::optional<std::vector<View*>> resolved = resolveLayoutMembers(snapshot->memberCount(), members);
    if (!resolved) {
      return false;
    }
    m_areas.restore(
        restoredArea(snapshot->master, *resolved), restoredArea(snapshot->stack, *resolved),
        restoredArea(snapshot->secondStack, *resolved), rules()
    );
    m_masterFrac = snapshot->masterFraction;
    restoreMaximized(*snapshot, members);
    m_targets.clear();
    rebuildColumns();
    return true;
  }

  void MasterStackLayout::rebuildColumns() {
    const MasterRules current = rules();
    m_areas.foldSecondStack(current);
    m_geometryStale = true;
    m_columns.clear();
    const double sideFrac = current.center() ? (1.0 - masterFrac()) / 2.0 : 1.0 - masterFrac();
    for (const MasterArea* area : m_areas.ordered(current)) {
      if (area == nullptr || area->empty()) {
        continue;
      }
      Column column;
      column.views = area->views;
      column.widthFrac = area == &m_areas.master() ? masterFrac() : sideFrac;
      if (area->tabs.tabbed()) {
        column.tabs.form(0, area->views.size(), area->tabs.active(), area->tabs.bar());
        // Export the group as one row of its rows' average extent without changing the rows restored by untabbing.
        const double weight = area->totalWeight();
        column.heightWeights.assign(area->views.size(), weight / static_cast<double>(area->views.size()));
      } else {
        column.heightWeights = area->weights;
      }
      m_columns.push_back(std::move(column));
    }
  }

  void MasterStackLayout::insertView(View* view, int /*columnIndex*/) {
    if (view == nullptr) {
      return;
    }
    m_areas.insert(view, rules());
    std::erase_if(m_targets, [view](const LayoutTarget& target) { return target.view == view; });
    rebuildColumns();
  }

  void MasterStackLayout::insertViewIntoColumn(View* view, int columnIndex, int rowIndex) {
    if (view == nullptr) {
      return;
    }
    m_areas.insertAt(view, columnIndex, rowIndex, rules());
    std::erase_if(m_targets, [view](const LayoutTarget& target) { return target.view == view; });
    rebuildColumns();
  }

  std::vector<MasterStackLayout::EmptyStack> MasterStackLayout::emptyStacks(const wlr_box& usable) const {
    std::vector<EmptyStack> stacks;
    const MasterGeometry shape = geometry(usable);
    const MasterBoxes boxes = shape.split();
    for (const int index : {0, static_cast<int>(m_columns.size())}) {
      const MasterArea* stack = m_areas.emptyStackAt(index, rules());
      if (stack == nullptr) {
        continue;
      }
      wlr_box box = stack == &m_areas.stack() ? boxes.stack : boxes.secondStack;
      box.x = index == 0 ? shape.content.x : shape.content.x + shape.content.width - box.width;
      stacks.push_back({.gap = index, .box = box});
    }
    return stacks;
  }

  wlr_box MasterStackLayout::emptyMasterBox(const wlr_box& usable) const {
    const MasterGeometry shape = geometry(usable);
    return masterIsCenter() ? shape.split().master : shape.content;
  }

  bool MasterStackLayout::openStack(View* view, int gap) {
    if (!m_areas.openStack(view, gap, rules())) {
      return false;
    }
    rebuildColumns();
    return true;
  }

  bool MasterStackLayout::consume(View* view, int direction) {
    if (!m_areas.sendAcross(view, direction, rules())) {
      return false;
    }
    rebuildColumns();
    return true;
  }

  bool MasterStackLayout::expel(View* view, int direction) { return consume(view, direction); }

  bool MasterStackLayout::consumeFrom(View* view, int direction) {
    if (!m_areas.pullAcross(view, direction, rules())) {
      return false;
    }
    rebuildColumns();
    return true;
  }

  bool MasterStackLayout::moveViewVertical(View* view, int direction) {
    // Tabs share one box, so the neighbour is the adjacent tab rather than whatever lies above or below.
    const MasterArea* area = m_areas.holding(view);
    if (area != nullptr && area->tabs.tabbed()) {
      return moveTab(view, direction < 0 ? -1 : 1);
    }
    View* neighbor = directionalNeighbor(m_targets, view, false, direction);
    if (neighbor == nullptr || area == nullptr || area != m_areas.holding(neighbor)) {
      return false;
    }
    return swapViews(view, neighbor);
  }

  bool MasterStackLayout::swapViews(View* a, View* b) {
    if (!m_areas.swapViews(a, b)) {
      return false;
    }
    swapTargetViews(m_targets, a, b);
    rebuildColumns();
    return true;
  }

  bool MasterStackLayout::promoteFromStack() {
    if (!m_areas.promote(rules())) {
      return false;
    }
    rebuildColumns();
    return true;
  }

  bool MasterStackLayout::demoteToStack() {
    if (!m_areas.demote(rules())) {
      return false;
    }
    rebuildColumns();
    return true;
  }

  void MasterStackLayout::removeView(View* view) {
    if (m_areas.holding(view) == nullptr) {
      return;
    }
    m_areas.remove(view, rules());
    std::erase_if(m_targets, [view](const LayoutTarget& target) { return target.view == view; });
    if (view == m_maximized) {
      m_maximized = nullptr;
    }
    rebuildColumns();
  }

  void MasterStackLayout::moveColumn(int from, int to) {
    if (m_areas.swapAreas(from, to, rules())) {
      rebuildColumns();
    }
  }

  void MasterStackLayout::arrange(const wlr_box& usable) {
    const MasterRules current = rules();
    m_areas.foldSecondStack(current);
    setMaximizedArea(usable);
    m_targets.clear();
    const MasterGeometry shape = geometry(usable);
    const MasterArea& master = m_areas.master();
    const MasterArea& stack = m_areas.stack();
    const MasterArea& secondStack = m_areas.secondStack();

    // An area without neighbours fills the content area. A centered master keeps its box even then.
    MasterBoxes boxes{.master = shape.content, .stack = shape.content, .secondStack = shape.content};
    if (!master.empty() && (current.center() || !stack.empty())) {
      boxes = shape.split();
    } else if (!stack.empty() && !secondStack.empty()) {
      boxes = shape.stacksOnly();
    }
    arrangeArea(stack, boxes.stack, shape.gap);
    arrangeArea(master, boxes.master, shape.gap);
    arrangeArea(secondStack, boxes.secondStack, shape.gap);
    rebuildColumns();
    m_geometryStale = false;
  }

  void MasterStackLayout::arrangeArea(const MasterArea& area, const wlr_box& box, int gap) {
    if (area.empty()) {
      return;
    }
    if (area.tabs.tabbed()) {
      // Every tab takes the whole area less its bar.
      const wlr_box shared = tabbedBox(box, area.views.size(), area.tabs.bar());
      for (View* view : area.views) {
        m_targets.push_back(
            {.view = view, .x = shared.x, .y = shared.y, .width = shared.width, .height = shared.height}
        );
      }
      return;
    }
    const int rowCount = static_cast<int>(area.views.size());
    const int available = box.height - std::max(0, rowCount - 1) * gap;
    const double weightSum = area.totalWeight();
    int y = box.y;
    int used = 0;
    for (int row = 0; row < rowCount; ++row) {
      int height = 1;
      if (row == rowCount - 1) {
        height = std::max(1, available - used);
      } else {
        height =
            std::max(1, static_cast<int>(std::lround(available * area.weights[static_cast<size_t>(row)] / weightSum)));
        used += height;
      }
      m_targets.push_back({
          .view = area.views[static_cast<size_t>(row)],
          .x = box.x,
          .y = y,
          .width = box.width,
          .height = height,
      });
      y += height + gap;
    }
  }

  wlr_box MasterStackLayout::targetBox(const View* view) const {
    wlr_box box{};
    return maximizedBox(view, box) ? box : boxOf(m_targets, view);
  }

  Layout::InitialSize MasterStackLayout::initialSize(
      const wlr_box& usable, bool /*wantMaximize*/, std::optional<double> /*ruleExtent*/,
      std::optional<int> /*ruleExtentPx*/, const View* /*splitAnchor*/
  ) const {
    const MasterRules current = rules();
    const MasterGeometry shape = geometry(usable);
    const MasterArea& master = m_areas.master();
    if (!current.center() && master.empty() && m_areas.stack().empty()) {
      return joiningSize(master, shape.content, shape.gap);
    }
    const MasterBoxes boxes = shape.split();
    if (master.empty() || current.newBecomesMaster) {
      return joiningSize(master, boxes.master, shape.gap);
    }
    const MasterArea& stack = m_areas.insertionStack(current);
    return joiningSize(stack, &stack == &m_areas.stack() ? boxes.stack : boxes.secondStack, shape.gap);
  }

  Layout::InitialSize MasterStackLayout::joiningSize(const MasterArea& area, const wlr_box& box, int gap) const {
    // A newcomer to an empty area starts it with the display new areas take; one joining a tabbed area takes the
    // shared box beside its bar, on whichever edge the bar is.
    const TabState tabs = area.empty() ? initialTabState() : area.tabs;
    if (tabs.tabbed()) {
      const wlr_box shared = tabbedBox(box, area.views.size() + 1, tabs.bar());
      return {.width = shared.width, .height = shared.height};
    }
    if (&area == &m_areas.master()) {
      return {.width = box.width, .height = box.height};
    }
    const int available = box.height - static_cast<int>(area.views.size()) * gap;
    const double weightSum = area.totalWeight() + 1.0;
    return {.width = box.width, .height = std::max(1, static_cast<int>(std::lround(available / weightSum)))};
  }

  std::optional<View*> MasterStackLayout::focusHorizontalLeaf(const View* view, int direction) const {
    // A structural change invalidates the boxes until the next arrange. Answering from them would send focus by the
    // old geometry, so the caller falls back to column and row order instead.
    if (m_geometryStale) {
      return std::nullopt;
    }
    return directionalNeighbor(visibleTargets(), view, true, direction);
  }

  std::optional<View*> MasterStackLayout::focusVerticalLeaf(const View* view, int direction) const {
    // Up and down walk a tabbed area's tabs in order and stop at either end, as they stop at a stack's ends.
    if (const MasterArea* area = m_areas.holding(view); area != nullptr && area->tabs.tabbed()) {
      const int target = area->rowOf(view) + (direction < 0 ? -1 : 1);
      if (target < 0 || target >= static_cast<int>(area->views.size())) {
        return nullptr;
      }
      return area->views[static_cast<size_t>(target)];
    }
    if (m_geometryStale) {
      return std::nullopt;
    }
    return directionalNeighbor(visibleTargets(), view, false, direction);
  }

  bool MasterStackLayout::cycleWidth(int columnIndex, int direction) {
    if (!m_areas.widthAdjustable(rules()) || m_areas.occupied(columnIndex, rules()) == nullptr) {
      return false;
    }
    return cycleFractionPreset(
        m_config->extentPresets, widthFraction(columnIndex), direction,
        [&](double fraction) { return setWidthFraction(columnIndex, fraction); },
        [&] { return widthFraction(columnIndex); }
    );
  }

  bool MasterStackLayout::toggleFullWidth(int columnIndex) { return toggleMaximizedColumn(columnIndex); }

  bool MasterStackLayout::isFullWidth(int columnIndex) const { return isMaximizedColumn(columnIndex); }

  bool MasterStackLayout::setWidthFraction(int columnIndex, double fraction) {
    if (!m_areas.widthAdjustable(rules())) {
      return false;
    }
    const MasterArea* area = m_areas.occupied(columnIndex, rules());
    if (area == nullptr) {
      return false;
    }
    const double used = std::clamp(fraction, 0.1, 0.9);
    if (area == &m_areas.master()) {
      m_masterFrac = used;
    } else {
      // A side column owns half of what the master leaves, so its fraction sets the master's complement.
      m_masterFrac = masterIsCenter() ? 1.0 - 2.0 * used : 1.0 - used;
    }
    m_masterFrac = std::clamp(m_masterFrac, 0.1, 0.9);
    m_maximized = nullptr;
    rebuildColumns();
    return true;
  }

  void MasterStackLayout::clearFullWidthState(int columnIndex) { clearMaximizedColumn(columnIndex); }

  double MasterStackLayout::widthFraction(int columnIndex) const {
    const MasterArea* area = m_areas.occupied(columnIndex, rules());
    if (area == nullptr) {
      return 1.0;
    }
    if (masterIsCenter()) {
      if (m_areas.master().empty()) {
        return m_areas.stack().empty() || m_areas.secondStack().empty() ? 1.0 : 0.5;
      }
      return area == &m_areas.master() ? masterFrac() : (1.0 - masterFrac()) / 2.0;
    }
    if (!m_areas.widthAdjustable(rules())) {
      return 1.0;
    }
    return area == &m_areas.master() ? masterFrac() : 1.0 - masterFrac();
  }

  double MasterStackLayout::heightFraction(const View* view) const {
    const MasterArea* area = m_areas.holding(view);
    if (area == nullptr || area->views.size() <= 1 || area->tabs.tabbed()) {
      return 1.0;
    }
    const int row = area->rowOf(view);
    const double total = area->totalWeight();
    return area->weights[static_cast<size_t>(row)] / total;
  }

  bool MasterStackLayout::setHeightFraction(View* view, double fraction) {
    MasterArea* area = m_areas.holding(view);
    if (area == nullptr || area->views.size() <= 1 || area->tabs.tabbed()) {
      return false;
    }
    const int row = area->rowOf(view);
    const auto index = static_cast<size_t>(row);
    const double total = area->totalWeight();
    const double others = total - area->weights[index];
    const double target = std::clamp(fraction, 0.1, 0.95);
    area->weights[index] = target * others / (1.0 - target);
    m_maximized = nullptr;
    rebuildColumns();
    return true;
  }

  uint32_t MasterStackLayout::resizableEdges(const View* view) const {
    const MasterArea* area = m_areas.holding(view);
    if (area == nullptr) {
      return 0;
    }
    uint32_t edges = 0;
    if (masterIsCenter()) {
      if (!m_areas.master().empty()) {
        // The master box is centered, so both of its margins move; a side column only borders the master.
        if (area == &m_areas.master()) {
          edges |= WLR_EDGE_LEFT | WLR_EDGE_RIGHT;
        } else {
          edges |= area == &m_areas.stack() ? WLR_EDGE_RIGHT : WLR_EDGE_LEFT;
        }
      }
    } else if (!m_areas.master().empty() && !m_areas.stack().empty()) {
      const bool masterLeft = rules().position == MasterPosition::Left;
      const bool areaIsLeft = (area == &m_areas.master()) == masterLeft;
      edges |= areaIsLeft ? WLR_EDGE_RIGHT : WLR_EDGE_LEFT;
    }
    if (area->tabs.tabbed()) {
      // Tabs share one box: there is no row boundary to drag.
      return edges;
    }
    const int row = area->rowOf(view);
    if (row > 0) {
      edges |= WLR_EDGE_TOP;
    }
    if (row >= 0 && row + 1 < static_cast<int>(area->views.size())) {
      edges |= WLR_EDGE_BOTTOM;
    }
    return edges;
  }

  uint32_t MasterStackLayout::resizeEdgesAt(const View* view, double cx, double cy) const {
    const wlr_box box = targetBox(view);
    if (box.width <= 0 || box.height <= 0) {
      return 0;
    }
    return sanitizeResizeEdges(view, resizeEdgesForPoint(box, cx, cy));
  }

  uint32_t MasterStackLayout::sanitizeResizeEdges(const View* view, uint32_t edges) const {
    return edges & resizableEdges(view);
  }

  double MasterStackLayout::sizeDifferencePerTravel(uint32_t edge) const {
    // A centered master grows by twice the travel while the column beside it shrinks by the travel.
    return masterIsCenter() && (edge & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT)) != 0 ? 3.0 : 2.0;
  }

  std::unique_ptr<ResizeGrab>
  MasterStackLayout::beginSplitResize(View* view, uint32_t preferred, uint32_t opposite, const wlr_box& usable) {
    uint32_t edges = sanitizeResizeEdges(view, preferred | opposite);
    if (masterIsCenter() && m_areas.holding(view) == &m_areas.master()) {
      if (m_areas.stack().empty()) {
        edges &= ~WLR_EDGE_LEFT;
      }
      if (m_areas.secondStack().empty()) {
        edges &= ~WLR_EDGE_RIGHT;
      }
    }
    return beginResize(view, (edges & preferred) != 0 ? preferred : edges, usable, true);
  }

  std::unique_ptr<ResizeGrab> MasterStackLayout::beginResize(View* view, uint32_t edges, const wlr_box& usable) {
    return beginResize(view, edges, usable, false);
  }

  std::unique_ptr<ResizeGrab>
  MasterStackLayout::beginResize(View* view, uint32_t edges, const wlr_box& usable, bool useLogicalSizes) {
    MasterArea* area = m_areas.holding(view);
    if (area == nullptr) {
      return nullptr;
    }
    const uint32_t allowed = edges & resizableEdges(view);

    MasterResizeGrab::Split split;
    if ((allowed & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT)) != 0) {
      split.fraction = &m_masterFrac;
      split.start = masterFrac();
      if (masterIsCenter()) {
        // Both margins move together, so the master grows by twice the edge travel.
        split.span = (contentArea(usable).width - 2 * m_config->totalGap) / 2.0;
        if (area == &m_areas.master()) {
          split.sign = (allowed & WLR_EDGE_RIGHT) != 0 ? 1.0 : -1.0;
        } else {
          split.sign = area == &m_areas.stack() ? -1.0 : 1.0;
        }
      } else {
        split.span = static_cast<double>(contentArea(usable).width - m_config->totalGap);
        split.sign = rules().position == MasterPosition::Left ? 1.0 : -1.0;
      }
    }

    MasterResizeGrab::Rows rows{.area = area};
    const int row = area->rowOf(view);
    if ((allowed & WLR_EDGE_TOP) != 0 && row > 0) {
      rows.upper = row - 1;
    } else if ((allowed & WLR_EDGE_BOTTOM) != 0 && row + 1 < static_cast<int>(area->views.size())) {
      rows.upper = row;
    }
    if (rows.upper >= 0) {
      const auto upper = static_cast<size_t>(rows.upper);
      rows.weightSum = area->weights[upper] + area->weights[upper + 1];
      if (useLogicalSizes) {
        // Read the logical sizes so multiple resize steps before the next arrange still accumulate.
        const int gaps = static_cast<int>(area->views.size() - 1) * m_config->totalGap;
        const double scale = std::max(0, contentArea(usable).height - gaps) / area->totalWeight();
        rows.upperHeight = area->weights[upper] * scale;
        rows.lowerHeight = area->weights[upper + 1] * scale;
      } else {
        rows.upperHeight = targetBox(area->views[upper]).height;
        rows.lowerHeight = targetBox(area->views[upper + 1]).height;
      }
    }

    if (split.fraction == nullptr && rows.upper < 0) {
      return nullptr;
    }
    m_maximized = nullptr;
    return std::make_unique<MasterResizeGrab>(this, split, rows);
  }

} // namespace umbriel
