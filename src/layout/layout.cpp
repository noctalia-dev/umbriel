#include "layout/layout.h"

#include "config/layout.h"
#include "layout/dwindle.h"
#include "layout/master.h"
#include "layout/scrolling.h"
#include "layout/stacking.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <ranges>
#include <utility>

extern "C" {
#include <wlr/util/box.h>
#include <wlr/util/edges.h>
}

namespace umbriel {

  wlr_box applyLayoutStruts(const wlr_box& area, const LayoutStruts& struts) {
    const auto coordinate = [](int value, int offset) {
      return static_cast<int>(std::clamp(
          static_cast<int64_t>(value) + offset, static_cast<int64_t>(std::numeric_limits<int>::min()),
          static_cast<int64_t>(std::numeric_limits<int>::max())
      ));
    };
    const auto extent = [](int value, int start, int end) {
      return static_cast<int>(std::clamp(
          static_cast<int64_t>(value) - start - end, int64_t{0}, static_cast<int64_t>(std::numeric_limits<int>::max())
      ));
    };
    return {
        .x = coordinate(area.x, struts.left),
        .y = coordinate(area.y, struts.top),
        .width = extent(area.width, struts.left, struts.right),
        .height = extent(area.height, struts.top, struts.bottom),
    };
  }

  std::optional<std::vector<View*>> resolveLayoutMembers(size_t memberCount, std::span<const LayoutMember> members) {
    std::vector<View*> resolved(memberCount, nullptr);
    for (const LayoutMember& member : members) {
      const auto id = static_cast<size_t>(member.id);
      if (member.view == nullptr
          || id >= resolved.size()
          || resolved[id] != nullptr
          || std::ranges::find(resolved, member.view) != resolved.end()) {
        return std::nullopt;
      }
      resolved[id] = member.view;
    }
    return resolved;
  }

  wlr_box Layout::contentArea(const wlr_box& usable) const {
    const int edgePad = m_config != nullptr ? m_config->edgePad : 0;
    return {
        .x = usable.x + edgePad,
        .y = usable.y + edgePad,
        .width = std::max(1, usable.width - 2 * edgePad),
        .height = std::max(1, usable.height - 2 * edgePad),
    };
  }

  bool Layout::isMaximizedColumn(int columnIndex) const {
    const std::vector<Column>& all = columns();
    return m_maximized != nullptr
        && columnIndex >= 0
        && columnIndex < static_cast<int>(all.size())
        && std::ranges::contains(all[static_cast<size_t>(columnIndex)].views, m_maximized);
  }

  bool Layout::toggleMaximizedColumn(int columnIndex) {
    const std::vector<Column>& all = columns();
    if (columnIndex < 0 || columnIndex >= static_cast<int>(all.size())) {
      return false;
    }
    const std::vector<View*>& views = all[static_cast<size_t>(columnIndex)].views;
    m_maximized = isMaximizedColumn(columnIndex) || views.empty() ? nullptr : views.front();
    return m_maximized != nullptr;
  }

  void Layout::clearMaximizedColumn(int columnIndex) {
    if (isMaximizedColumn(columnIndex)) {
      m_maximized = nullptr;
    }
  }

  void Layout::setMaximizedArea(const wlr_box& usable) {
    const wlr_box area = contentArea(usable);
    m_maximizedArea = {.x = area.x, .y = area.y, .width = area.width, .height = area.height};
  }

  bool Layout::maximizedBox(const View* view, wlr_box& box) const {
    if (view == nullptr || view != m_maximized) {
      return false;
    }
    box = {
        .x = m_maximizedArea.x,
        .y = m_maximizedArea.y,
        .width = m_maximizedArea.width,
        .height = m_maximizedArea.height,
    };
    return true;
  }

  void Layout::saveMaximized(LayoutSnapshot& snapshot, std::span<const LayoutMember> members) const {
    const auto it = std::ranges::find(members, m_maximized, &LayoutMember::view);
    snapshot.maximized = m_maximized != nullptr && it != members.end() ? std::optional{it->id} : std::nullopt;
  }

  void Layout::restoreMaximized(const LayoutSnapshot& snapshot, std::span<const LayoutMember> members) {
    const auto it =
        snapshot.maximized ? std::ranges::find(members, *snapshot.maximized, &LayoutMember::id) : members.end();
    m_maximized = it != members.end() ? it->view : nullptr;
  }

  int Layout::fractionalWidth(int viewportPrimary, double fraction) const {
    const int gap = m_config != nullptr ? m_config->totalGap : 0;
    return std::max(1, static_cast<int>(std::lround(fraction * (viewportPrimary + gap) - gap)));
  }

  bool tabBarShown(const ResolvedLayoutConfig& config, size_t tabs, std::optional<bool> bar) {
    if (bar) {
      return *bar;
    }
    return config.tabs.barVisible && (!config.tabs.hideWhenSingle || tabs > 1);
  }

  int Layout::tabBarReserve(size_t tabs, std::optional<bool> bar) const {
    if (m_config == nullptr || !tabBarShown(*m_config, tabs, bar)) {
      return 0;
    }
    return m_config->tabs.barHeight + m_config->tabs.barGap;
  }

  wlr_box Layout::tabbedBox(const wlr_box& box, size_t tabs, std::optional<bool> bar) const {
    const TabBarPosition position = m_config != nullptr ? m_config->tabs.barPosition : TabBarPosition::Top;
    const bool across = tabBarAcross(position);
    // A unit too small for its bar keeps one pixel for its tabs.
    const int reserve = std::min(tabBarReserve(tabs, bar), std::max(0, (across ? box.height : box.width) - 1));
    wlr_box shared = box;
    (across ? shared.height : shared.width) -= reserve;
    if (position == TabBarPosition::Top) {
      shared.y += reserve;
    } else if (position == TabBarPosition::Left) {
      shared.x += reserve;
    }
    return shared;
  }

  wlr_box Layout::tileBox(const View* view) const {
    wlr_box box = targetBox(view);
    const int column = columnOf(view);
    const TabGroup* group = column >= 0 ? tabGroupOf(columns()[static_cast<size_t>(column)], view) : nullptr;
    if (group == nullptr) {
      return box;
    }
    const TabBarPosition position = m_config != nullptr ? m_config->tabs.barPosition : TabBarPosition::Top;
    const int reserve = tabBarReserve(group->count, group->bar);
    (tabBarAcross(position) ? box.height : box.width) += reserve;
    if (position == TabBarPosition::Top) {
      box.y -= reserve;
    } else if (position == TabBarPosition::Left) {
      box.x -= reserve;
    }
    return box;
  }

  bool Layout::opensTabbed() const {
    return m_config != nullptr && m_config->tabs.defaultDisplay == ColumnDisplay::Tabbed;
  }

  TabState Layout::initialTabState() const {
    TabState tabs;
    tabs.setTabbed(opensTabbed(), 0);
    return tabs;
  }

  int columnHolding(std::span<const Column> columns, const View* view) {
    const auto it = std::ranges::find_if(columns, [view](const Column& column) {
      return std::ranges::contains(column.views, view);
    });
    return it == columns.end() ? -1 : static_cast<int>(it - columns.begin());
  }

  std::optional<size_t> rowHolding(const Column& column, const View* view) {
    const auto it = std::ranges::find(column.views, view);
    if (view == nullptr || it == column.views.end()) {
      return std::nullopt;
    }
    return static_cast<size_t>(it - column.views.begin());
  }

  const TabGroup* tabGroupOf(const Column& column, const View* view) {
    const std::optional<size_t> row = rowHolding(column, view);
    return row ? column.tabs.groupAt(*row) : nullptr;
  }

  View* unitEntry(const Column& column, size_t row) {
    if (row >= column.views.size()) {
      return nullptr;
    }
    const size_t shown = column.tabs.unitShown(row);
    return shown < column.views.size() ? column.views[shown] : column.views[row];
  }

  View* columnEntry(const Column& column) { return unitEntry(column, 0); }

  bool hiddenTab(const Column& column, const View* view) {
    const std::optional<size_t> row = rowHolding(column, view);
    return row && column.tabs.hidden(*row);
  }

  std::vector<View*> Layout::focusPeers(const View* from, const View* target) const {
    if (target == nullptr) {
      return {};
    }
    const int column = columnOf(target);
    if (column < 0 || column == columnOf(from)) {
      return {};
    }
    const Column& peers = columns()[static_cast<size_t>(column)];
    // Entering a column lands on a window it shows, never on a hidden tab, however recently it was focused.
    std::vector<View*> shown;
    shown.reserve(peers.views.size());
    for (size_t row = 0; row < peers.views.size(); ++row) {
      if (!peers.tabs.hidden(row)) {
        shown.push_back(peers.views[row]);
      }
    }
    return shown;
  }

  wlr_box boxOf(std::span<const LayoutTarget> targets, const View* view) {
    const auto it = std::ranges::find(targets, view, &LayoutTarget::view);
    if (it == targets.end()) {
      return {};
    }
    return {.x = it->x, .y = it->y, .width = it->width, .height = it->height};
  }

  void swapTargetViews(std::span<LayoutTarget> targets, View* a, View* b) {
    for (LayoutTarget& target : targets) {
      if (target.view == a) {
        target.view = b;
      } else if (target.view == b) {
        target.view = a;
      }
    }
  }

  View* spatialFocusNeighbor(
      const LayoutTarget& source, std::span<const LayoutTarget> candidates, bool horizontal, int direction
  ) {
    if (source.width <= 0 || source.height <= 0 || direction == 0) {
      return nullptr;
    }
    const double centerX = source.x + source.width / 2.0;
    const double centerY = source.y + source.height / 2.0;
    View* best = nullptr;
    double bestDistanceSquared = std::numeric_limits<double>::infinity();
    for (const auto& box : candidates) {
      if (box.view == nullptr || box.view == source.view || box.width <= 0 || box.height <= 0) {
        continue;
      }
      const double dx = box.x + box.width / 2.0 - centerX;
      const double dy = box.y + box.height / 2.0 - centerY;
      // Assign exact diagonals to the horizontal sectors so each center has only one direction.
      if (horizontal != (std::abs(dx) >= std::abs(dy)) || (horizontal ? dx : dy) * direction <= 0) {
        continue;
      }
      const double distanceSquared = dx * dx + dy * dy;
      if (distanceSquared < bestDistanceSquared) {
        best = box.view;
        bestDistanceSquared = distanceSquared;
      }
    }
    return best;
  }

  View* directionalNeighbor(std::span<const LayoutTarget> targets, const View* view, bool horizontal, int direction) {
    if (view == nullptr || direction == 0) {
      return nullptr;
    }

    const auto sourceIt =
        std::ranges::find_if(targets, [view](const LayoutTarget& target) { return target.view == view; });
    if (sourceIt == targets.end()) {
      return nullptr;
    }

    const LayoutTarget& source = *sourceIt;
    View* best = nullptr;
    int bestGap = std::numeric_limits<int>::max();
    int bestOverlap = -1;
    int bestCenterDistance = std::numeric_limits<int>::max();

    for (const LayoutTarget& candidate : targets) {
      if (candidate.view == nullptr || candidate.view == view) {
        continue;
      }

      int gap = 0;
      int overlap = 0;
      int centerDistance = 0;
      if (horizontal) {
        gap = direction < 0 ? source.x - (candidate.x + candidate.width) : candidate.x - (source.x + source.width);
        overlap = std::min(source.y + source.height, candidate.y + candidate.height) - std::max(source.y, candidate.y);
        centerDistance = std::abs((2 * source.y + source.height) - (2 * candidate.y + candidate.height));
      } else {
        gap = direction < 0 ? source.y - (candidate.y + candidate.height) : candidate.y - (source.y + source.height);
        overlap = std::min(source.x + source.width, candidate.x + candidate.width) - std::max(source.x, candidate.x);
        centerDistance = std::abs((2 * source.x + source.width) - (2 * candidate.x + candidate.width));
      }

      if (gap < 0 || overlap <= 0) {
        continue;
      }
      if (gap < bestGap
          || (gap == bestGap && overlap > bestOverlap)
          || (gap == bestGap && overlap == bestOverlap && centerDistance < bestCenterDistance)) {
        best = candidate.view;
        bestGap = gap;
        bestOverlap = overlap;
        bestCenterDistance = centerDistance;
      }
    }
    return best;
  }

  std::unique_ptr<Layout> createLayout(LayoutMode mode) {
    switch (mode) {
    case LayoutMode::Dwindle:
      return std::make_unique<DwindleLayout>();
    case LayoutMode::Master:
      return std::make_unique<MasterStackLayout>();
    case LayoutMode::Scrolling:
      return std::make_unique<ScrollingLayout>();
    case LayoutMode::Stacking:
      return std::make_unique<StackingLayout>();
    }
    std::unreachable();
  }

  uint32_t resizeEdgesForPoint(const wlr_box& box, double cx, double cy) {
    const double px = cx - box.x;
    const double py = cy - box.y;
    uint32_t edges = 0;
    if (px < box.width / 3.0) {
      edges |= WLR_EDGE_LEFT;
    } else if (px > 2.0 * box.width / 3.0) {
      edges |= WLR_EDGE_RIGHT;
    }
    if (py < box.height / 3.0) {
      edges |= WLR_EDGE_TOP;
    } else if (py > 2.0 * box.height / 3.0) {
      edges |= WLR_EDGE_BOTTOM;
    }
    return edges;
  }

  std::optional<TileEdgeHit> tileEdgeAt(std::span<const wlr_box> tiles, int spacing, int inset, double cx, double cy) {
    const int reach = (spacing + 1) / 2;
    for (size_t index = 0; index < tiles.size(); ++index) {
      const wlr_box& tile = tiles[index];
      const int right = tile.x + tile.width;
      const int bottom = tile.y + tile.height;
      if (cx < tile.x - reach || cx >= right + reach || cy < tile.y - reach || cy >= bottom + reach) {
        continue;
      }
      uint32_t edges = 0;
      if (cx < tile.x + inset) {
        edges |= WLR_EDGE_LEFT;
      } else if (cx >= right - inset) {
        edges |= WLR_EDGE_RIGHT;
      }
      if (cy < tile.y + inset) {
        edges |= WLR_EDGE_TOP;
      } else if (cy >= bottom - inset) {
        edges |= WLR_EDGE_BOTTOM;
      }
      if (edges == 0) {
        return std::nullopt;
      }
      return TileEdgeHit{.tile = index, .edges = edges};
    }
    return std::nullopt;
  }

  std::optional<size_t>
  tileAcross(std::span<const wlr_box> tiles, int spacing, size_t tile, uint32_t edge, double cx, double cy) {
    const wlr_box& own = tiles[tile];
    // The near side of a tile across, measured towards `own`; it sits within the spacing outside that edge.
    const auto gapTo = [&](const wlr_box& other) {
      switch (edge) {
      case WLR_EDGE_LEFT:
        return own.x - (other.x + other.width);
      case WLR_EDGE_RIGHT:
        return other.x - (own.x + own.width);
      case WLR_EDGE_TOP:
        return own.y - (other.y + other.height);
      default:
        return other.y - (own.y + own.height);
      }
    };
    const bool horizontal = (edge & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT)) != 0;
    for (size_t index = 0; index < tiles.size(); ++index) {
      const wlr_box& other = tiles[index];
      const int gap = gapTo(other);
      const bool beside = horizontal ? cy >= other.y - spacing && cy < other.y + other.height + spacing
                                     : cx >= other.x - spacing && cx < other.x + other.width + spacing;
      if (index != tile && gap >= 0 && gap <= spacing + 1 && beside) {
        return index;
      }
    }
    return std::nullopt;
  }

} // namespace umbriel
