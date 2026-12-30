#include "layout/master_areas.h"

#include <algorithm>
#include <numeric>
#include <utility>

namespace umbriel {

  namespace {

    void insertRow(MasterArea& area, size_t row, View* view, double weight, const MasterRules& rules) {
      if (area.empty()) {
        area.tabs = rules.initialTabs;
      }
      row = std::min(row, area.views.size());
      area.views.insert(area.views.begin() + static_cast<std::ptrdiff_t>(row), view);
      area.weights.insert(area.weights.begin() + static_cast<std::ptrdiff_t>(row), weight);
      area.tabs.rowInserted(row, area.views.size());
    }

    double eraseRow(MasterArea& area, size_t row) {
      const double weight = area.weights[row];
      area.views.erase(area.views.begin() + static_cast<std::ptrdiff_t>(row));
      area.weights.erase(area.weights.begin() + static_cast<std::ptrdiff_t>(row));
      area.tabs.rowErased(row, area.views.size());
      return weight;
    }

    // Moves row `row` of `from` to row `at` of `to` with its weight.
    void moveRow(MasterArea& from, size_t row, MasterArea& to, size_t at, const MasterRules& rules) {
      View* view = from.views[row];
      insertRow(to, at, view, eraseRow(from, row), rules);
    }

    // The row a window joining `area` by consume lands on.
    size_t joinRow(const MasterArea& area, const MasterRules& rules) {
      if (area.tabs.tabbed() && !area.empty() && rules.newTabPosition == NewTabPosition::AfterActive) {
        return area.tabs.active() + 1;
      }
      return area.views.size();
    }

  } // namespace

  int MasterArea::rowOf(const View* view) const {
    const auto it = std::ranges::find(views, view);
    return it == views.end() ? -1 : static_cast<int>(it - views.begin());
  }

  std::optional<size_t> MasterArea::shownTab() const {
    return tabs.tabbed() && tabs.active() < views.size() ? std::optional(tabs.active()) : std::nullopt;
  }

  View* MasterArea::entry() const { return views.empty() ? nullptr : views[shownTab().value_or(0)]; }

  double MasterArea::totalWeight() const { return std::accumulate(weights.begin(), weights.end(), 0.0); }

  void MasterArea::swapRows(size_t first, size_t second) {
    std::swap(views[first], views[second]);
    std::swap(weights[first], weights[second]);
    tabs.rowsSwapped(first, second);
  }

  std::array<const MasterArea*, 3> MasterAreas::ordered(const MasterRules& rules) const {
    switch (rules.position) {
    case MasterPosition::Left:
      return {&m_master, &m_stack, nullptr};
    case MasterPosition::Right:
      return {&m_stack, &m_master, nullptr};
    case MasterPosition::Center:
      return {&m_stack, &m_master, &m_secondStack};
    }
    std::unreachable();
  }

  MasterArea* MasterAreas::holding(const View* view) { return editable(std::as_const(*this).holding(view)); }

  const MasterArea* MasterAreas::holding(const View* view) const {
    for (const MasterArea* area : {&m_master, &m_stack, &m_secondStack}) {
      if (std::ranges::contains(area->views, view)) {
        return area;
      }
    }
    return nullptr;
  }

  const MasterArea* MasterAreas::occupied(int column, const MasterRules& rules) const {
    if (column < 0) {
      return nullptr;
    }
    int visibleIndex = 0;
    for (const MasterArea* area : ordered(rules)) {
      if (area == nullptr || area->empty()) {
        continue;
      }
      if (visibleIndex == column) {
        return area;
      }
      ++visibleIndex;
    }
    return nullptr;
  }

  const MasterArea* MasterAreas::emptyStackAt(int gap, const MasterRules& rules) const {
    if (m_master.empty()) {
      return nullptr;
    }
    // Stacks sit outside the master area, so an empty one is always first or last in visual order.
    const std::array<const MasterArea*, 3> areas = ordered(rules);
    const auto occupiedCount = static_cast<int>(std::ranges::count_if(areas, [](const MasterArea* area) {
      return area != nullptr && !area->empty();
    }));
    const MasterArea* edge = nullptr;
    if (gap == 0) {
      edge = areas[0];
    } else if (gap == occupiedCount) {
      edge = areas[2] != nullptr ? areas[2] : areas[1];
    }
    return edge != nullptr && edge != &m_master && edge->empty() ? edge : nullptr;
  }

  const MasterArea& MasterAreas::insertionStack(const MasterRules& rules) const {
    return rules.center() && m_secondStack.views.size() < m_stack.views.size() ? m_secondStack : m_stack;
  }

  MasterArea* MasterAreas::promotionStack(const MasterRules& rules) {
    if (rules.center() && m_secondStack.views.size() > m_stack.views.size()) {
      return &m_secondStack;
    }
    return m_stack.empty() ? nullptr : &m_stack;
  }

  void MasterAreas::restore(MasterArea master, MasterArea stack, MasterArea secondStack, const MasterRules& rules) {
    m_master = std::move(master);
    m_stack = std::move(stack);
    m_secondStack = std::move(secondStack);
    if (m_master.empty()) {
      promote(rules);
    }
    foldSecondStack(rules);
  }

  void MasterAreas::foldSecondStack(const MasterRules& rules) {
    if (rules.center() || m_secondStack.empty()) {
      return;
    }
    for (size_t row = 0; row < m_secondStack.views.size(); ++row) {
      insertRow(m_stack, m_stack.views.size(), m_secondStack.views[row], m_secondStack.weights[row], rules);
    }
    m_secondStack = {};
  }

  void MasterAreas::insert(View* view, const MasterRules& rules) {
    erase(view);
    if (m_master.empty()) {
      insertRow(m_master, 0, view, 1.0, rules);
      return;
    }
    MasterArea& stack = *editable(&insertionStack(rules));
    if (rules.newBecomesMaster) {
      // The master count does not change, so the last master row drops to the stack top with its weight.
      // The newcomer joins first, so a master area of one never empties and keeps its display.
      insertRow(m_master, 0, view, 1.0, rules);
      moveRow(m_master, m_master.views.size() - 1, stack, 0, rules);
      return;
    }
    insertRow(stack, rules.newOnTop ? 0 : stack.views.size(), view, 1.0, rules);
  }

  bool MasterAreas::insertAt(View* view, int column, int row, const MasterRules& rules) {
    erase(view);
    MasterArea* destination = empty() ? &m_master : editable(occupied(column, rules));
    if (destination == nullptr) {
      return false;
    }
    const int at = std::clamp(row, 0, static_cast<int>(destination->views.size()));
    insertRow(*destination, static_cast<size_t>(at), view, 1.0, rules);
    return true;
  }

  bool MasterAreas::openStack(View* view, int gap, const MasterRules& rules) {
    MasterArea* stack = editable(emptyStackAt(gap, rules));
    if (view == nullptr || stack == nullptr || holding(view) != nullptr) {
      return false;
    }
    insertRow(*stack, 0, view, 1.0, rules);
    return true;
  }

  void MasterAreas::erase(const View* view) {
    if (MasterArea* area = holding(view)) {
      eraseRow(*area, static_cast<size_t>(area->rowOf(view)));
    }
  }

  void MasterAreas::remove(const View* view, const MasterRules& rules) {
    MasterArea* area = holding(view);
    if (area == nullptr) {
      return;
    }
    erase(view);
    if (area == &m_master) {
      if (m_master.empty()) {
        promote(rules);
      }
      return;
    }
    if (!rules.center() || m_master.empty()) {
      return;
    }
    MasterArea& other = area == &m_stack ? m_secondStack : m_stack;
    // Keep balanced stacks balanced without undoing deliberate imbalances or splitting tab groups.
    if (other.views.size() == area->views.size() + 2
        && !other.tabs.tabbed()
        && (!area->tabs.tabbed() || area->empty())) {
      moveRow(other, other.views.size() - 1, *area, area->views.size(), rules);
    }
  }

  std::optional<MasterAreas::Neighbors>
  MasterAreas::neighbors(const View* view, int direction, const MasterRules& rules) {
    MasterArea* own = holding(view);
    if (own == nullptr || (direction != -1 && direction != 1)) {
      return std::nullopt;
    }
    const std::array<const MasterArea*, 3> areas = ordered(rules);
    const auto target = std::ranges::find(areas, own) - areas.begin() + direction;
    if (target < 0 || target >= static_cast<std::ptrdiff_t>(areas.size())) {
      return std::nullopt;
    }
    MasterArea* other = editable(areas[static_cast<size_t>(target)]);
    return other != nullptr ? std::optional(Neighbors{.own = own, .other = other}) : std::nullopt;
  }

  bool MasterAreas::sendAcross(View* view, int direction, const MasterRules& rules) {
    const std::optional<Neighbors> pair = neighbors(view, direction, rules);
    if (!pair) {
      return false;
    }
    moveRow(*pair->own, static_cast<size_t>(pair->own->rowOf(view)), *pair->other, joinRow(*pair->other, rules), rules);
    return true;
  }

  bool MasterAreas::pullAcross(const View* view, int direction, const MasterRules& rules) {
    const std::optional<Neighbors> pair = neighbors(view, direction, rules);
    if (!pair || pair->other->empty()) {
      return false;
    }
    MasterArea& source = *pair->other;
    MasterArea& destination = *pair->own;
    // The pulled window lands beside the focused row: among its area's tabs when the area is tabbed, otherwise
    // directly below it. Focus stays where it was either way.
    const size_t landing =
        destination.tabs.tabbed() ? joinRow(destination, rules) : static_cast<size_t>(destination.rowOf(view) + 1);
    moveRow(source, static_cast<size_t>(source.rowOf(source.entry())), destination, landing, rules);
    return true;
  }

  bool MasterAreas::swapViews(View* a, View* b) {
    MasterArea* firstArea = holding(a);
    MasterArea* secondArea = holding(b);
    if (a == b || firstArea == nullptr || secondArea == nullptr) {
      return false;
    }
    const auto first = static_cast<size_t>(firstArea->rowOf(a));
    const auto second = static_cast<size_t>(secondArea->rowOf(b));
    if (firstArea == secondArea) {
      firstArea->tabs.rowsSwapped(first, second);
    }
    std::swap(firstArea->views[first], secondArea->views[second]);
    return true;
  }

  bool MasterAreas::swapAreas(int from, int to, const MasterRules& rules) {
    MasterArea* source = editable(occupied(from, rules));
    MasterArea* destination = editable(occupied(to, rules));
    if (source == nullptr || destination == nullptr || source == destination) {
      return false;
    }
    std::swap(*source, *destination);
    return true;
  }

  bool MasterAreas::promote(const MasterRules& rules) {
    MasterArea* stack = promotionStack(rules);
    if (stack == nullptr) {
      return false;
    }
    moveRow(*stack, 0, m_master, m_master.views.size(), rules);
    return true;
  }

  bool MasterAreas::demote(const MasterRules& rules) {
    if (m_master.views.size() < 2) {
      return false;
    }
    moveRow(m_master, m_master.views.size() - 1, *editable(&insertionStack(rules)), 0, rules);
    return true;
  }

} // namespace umbriel
