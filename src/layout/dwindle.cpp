#include "layout/dwindle.h"

#include "config/config.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <ranges>

// wlr_box and WLR_EDGE_* only; see the note in scrolling.cpp.
extern "C" {
#include <wlr/util/box.h>
#include <wlr/util/edges.h>
}

namespace umbriel {

  namespace {

    struct DwindleSnapshot final : LayoutSnapshot {
      struct SavedNode {
        DwindleLayout::Node::Type type = DwindleLayout::Node::Leaf;
        std::unique_ptr<SavedNode> left;
        std::unique_ptr<SavedNode> right;
        double ratio = 0.5;
        bool locked = false;
        // Every window of a leaf, in tab order. A single-window leaf has one entry.
        std::vector<LayoutMemberId> leafMembers;
        bool tabbed = false;
        size_t active = 0;
        std::optional<bool> bar;
      };

      LayoutMode mode() const override { return LayoutMode::Dwindle; }
      size_t memberCount() const override { return members; }

      std::unique_ptr<SavedNode> root;
      size_t members = 0;
    };

    View* leafShown(const DwindleLayout::Node* node) {
      if (node == nullptr || node->views.empty()) {
        return nullptr;
      }
      if (!node->tabs.tabbed()) {
        return node->views.front();
      }
      return node->views[std::min(node->tabs.active(), node->views.size() - 1)];
    }

    void setSoleView(DwindleLayout::Node* node, View* view) {
      node->views.clear();
      node->tabs = {};
      if (view != nullptr) {
        node->views.push_back(view);
      }
    }

    size_t viewIndex(const DwindleLayout::Node* node, const View* view) {
      if (node == nullptr) {
        return 0;
      }
      const auto it = std::ranges::find(node->views, view);
      return it == node->views.end() ? node->views.size() : static_cast<size_t>(it - node->views.begin());
    }

  } // namespace

  DwindleLayout::Node* DwindleLayout::findNode(const View* view) const {
    if (m_root == nullptr) {
      return nullptr;
    }
    std::vector<Node*> stack;
    stack.push_back(m_root.get());
    while (!stack.empty()) {
      Node* node = stack.back();
      stack.pop_back();
      if (node->type == Node::Leaf) {
        if (std::ranges::find(node->views, view) != node->views.end()) {
          return node;
        }
      } else {
        if (node->right != nullptr) {
          stack.push_back(node->right.get());
        }
        if (node->left != nullptr) {
          stack.push_back(node->left.get());
        }
      }
    }
    return nullptr;
  }

  DwindleLayout::Node* DwindleLayout::nodeAtFlatIndex(int index) const {
    if (m_root == nullptr || index < 0) {
      return nullptr;
    }
    int count = 0;
    std::vector<Node*> stack;
    stack.push_back(m_root.get());
    Node* node = nullptr;
    while (!stack.empty()) {
      node = stack.back();
      stack.pop_back();
      if (node->type == Node::Leaf) {
        if (count == index) {
          return node;
        }
        ++count;
      } else {
        if (node->right != nullptr) {
          stack.push_back(node->right.get());
        }
        if (node->left != nullptr) {
          stack.push_back(node->left.get());
        }
      }
    }
    return nullptr;
  }

  std::vector<DwindleLayout::Split> DwindleLayout::splits(Node* node, Node::Type type) const {
    std::vector<Split> result;
    Node* child = node;
    while (child != nullptr && child->parent != nullptr) {
      Node* parent = child->parent;
      if (parent->type == type) {
        result.push_back({.node = parent, .first = parent->left.get() == child});
      }
      child = parent;
    }

    double outerProduct = 1.0;
    for (auto& split : std::views::reverse(result)) {
      split.outerProduct = outerProduct;
      outerProduct *= splitShare(split);
    }
    return result;
  }

  double DwindleLayout::splitShare(const Split& split) {
    return split.first ? split.node->ratio : 1.0 - split.node->ratio;
  }

  void DwindleLayout::setSplitShare(const Split& split, double share) {
    split.node->ratio = split.first ? share : 1.0 - share;
  }

  bool DwindleLayout::applyFraction(const std::vector<Split>& splits, double fraction) {
    if (splits.empty()) {
      return false;
    }

    const double used = std::clamp(fraction, 0.1, 1.0);
    double innerProduct = 1.0;
    for (const Split& split : splits) {
      const double denominator = innerProduct * split.outerProduct;
      const double desired = denominator > 0.0 ? used / denominator : std::numeric_limits<double>::infinity();
      const double applied = std::clamp(desired, 0.1, 0.9);
      setSplitShare(split, applied);
      innerProduct *= applied;
      if (applied == desired) {
        break;
      }
    }
    return true;
  }

  void DwindleLayout::splitLeaf(Node* node, View* newView, Node::Type split, bool newFirst) {
    if (node == nullptr) {
      return;
    }
    // The leaf becomes the split. Its windows, including a tab group, stay together on one side.
    std::vector<View*> oldViews = std::move(node->views);
    const TabState oldTabs = node->tabs;
    node->views.clear();
    node->tabs = {};
    node->type = split;
    node->ratio = 0.5;

    auto first = std::make_unique<Node>();
    first->type = Node::Leaf;
    first->parent = node;

    auto second = std::make_unique<Node>();
    second->type = Node::Leaf;
    second->parent = node;

    Node* kept = newFirst ? second.get() : first.get();
    Node* added = newFirst ? first.get() : second.get();
    kept->views = std::move(oldViews);
    kept->tabs = oldTabs;
    if (newView != nullptr) {
      added->views.push_back(newView);
    }

    node->left = std::move(first);
    node->right = std::move(second);
  }

  void DwindleLayout::detachNode(Node* node) {
    if (node == nullptr) {
      return;
    }
    Node* parent = node->parent;
    if (parent == nullptr) {
      m_root.reset();
      return;
    }
    Node* grandparent = parent->parent;
    Node* sibling = (parent->left.get() == node) ? parent->right.get() : parent->left.get();
    if (sibling == nullptr) {
      if (grandparent != nullptr) {
        if (grandparent->left.get() == parent) {
          grandparent->left.reset();
        } else {
          grandparent->right.reset();
        }
      } else {
        m_root.reset();
      }
      return;
    }
    sibling->parent = nullptr;
    std::unique_ptr<Node> ownedSibling;
    if (parent->left.get() == node) {
      ownedSibling = std::move(parent->right);
    } else {
      ownedSibling = std::move(parent->left);
    }
    parent->left.reset();
    parent->right.reset();
    ownedSibling->parent = grandparent;
    if (grandparent != nullptr) {
      if (grandparent->left.get() == parent) {
        grandparent->left = std::move(ownedSibling);
      } else {
        grandparent->right = std::move(ownedSibling);
      }
    } else {
      m_root = std::move(ownedSibling);
    }
  }

  void DwindleLayout::arrangeNode(Node* node, const wlr_box& area) {
    if (node == nullptr || area.width <= 0 || area.height <= 0) {
      return;
    }
    node->areaX = area.x;
    node->areaY = area.y;
    node->areaW = area.width;
    node->areaH = area.height;
    if (node->type == Node::Leaf) {
      if (node->views.empty()) {
        return;
      }
      wlr_box box = area;
      if (node->tabs.tabbed()) {
        box = tabbedBox(area, node->views.size(), node->tabs.bar());
      }
      const auto place = [&](View* view) {
        if (view == nullptr) {
          return;
        }
        m_targets.push_back({.view = view, .x = box.x, .y = box.y, .width = box.width, .height = box.height});
      };
      if (node->tabs.tabbed()) {
        for (View* view : node->views) {
          place(view);
        }
      } else {
        place(leafShown(node));
      }
      return;
    }

    if (node->type == Node::AutoSplit || (!node->locked && !m_config->dwindle.preserveSplit)) {
      // AutoSplit and unlocked splits follow the longer edge. With preserve_split enabled, the first arrange resolves
      // AutoSplit and then freezes it, while explicit directional drops remain fixed.
      node->type = area.width >= area.height ? Node::HSplit : Node::VSplit;
    }

    const int gap = m_config->totalGap;
    const double ratio = std::clamp(node->ratio, 0.1, 0.9);

    if (node->type == Node::HSplit) {
      const int totalWidth = area.width;
      const int leftWidth = std::max(1, static_cast<int>(std::lround(ratio * totalWidth)) - gap / 2);
      const int rightWidth = std::max(1, totalWidth - leftWidth - gap);

      wlr_box leftArea = area;
      leftArea.width = leftWidth;
      wlr_box rightArea = area;
      rightArea.x = area.x + leftWidth + gap;
      rightArea.width = rightWidth;

      if (node->left != nullptr) {
        arrangeNode(node->left.get(), leftArea);
      }
      if (node->right != nullptr) {
        arrangeNode(node->right.get(), rightArea);
      }
    } else {
      const int totalHeight = area.height;
      const int topHeight = std::max(1, static_cast<int>(std::lround(ratio * totalHeight)) - gap / 2);
      const int bottomHeight = std::max(1, totalHeight - topHeight - gap);

      wlr_box topArea = area;
      topArea.height = topHeight;
      wlr_box bottomArea = area;
      bottomArea.y = area.y + topHeight + gap;
      bottomArea.height = bottomHeight;

      if (node->left != nullptr) {
        arrangeNode(node->left.get(), topArea);
      }
      if (node->right != nullptr) {
        arrangeNode(node->right.get(), bottomArea);
      }
    }
  }

  void DwindleLayout::collectColumns(const Node* node) {
    if (node == nullptr) {
      return;
    }
    if (node->type == Node::Leaf) {
      if (node->views.empty()) {
        return;
      }
      Column col;
      col.widthFrac = 0.5;
      if (node->tabs.tabbed()) {
        col.views = node->views;
        const size_t active = std::min(node->tabs.active(), node->views.size() - 1);
        col.tabs.form(0, node->views.size(), active, node->tabs.bar());
        col.heightWeights.assign(node->views.size(), 1.0);
      } else if (View* shown = leafShown(node)) {
        col.views.push_back(shown);
        col.heightWeights.push_back(1.0);
      }
      if (!col.views.empty()) {
        m_flatColumns.push_back(std::move(col));
      }
      return;
    }
    if (node->left != nullptr) {
      collectColumns(node->left.get());
    }
    if (node->right != nullptr) {
      collectColumns(node->right.get());
    }
  }

  void DwindleLayout::rebuildFlatColumns() {
    m_flatColumns.clear();
    collectColumns(m_root.get());
  }

  bool DwindleLayout::swapLeafViews(Node* first, Node* second) {
    if (first == nullptr
        || second == nullptr
        || first == second
        || first->type != Node::Leaf
        || second->type != Node::Leaf) {
      return false;
    }
    const bool simple =
        first->views.size() <= 1 && second->views.size() <= 1 && !first->tabs.tabbed() && !second->tabs.tabbed();
    View* firstView = first->views.empty() ? nullptr : first->views.front();
    View* secondView = second->views.empty() ? nullptr : second->views.front();
    std::swap(first->views, second->views);
    std::swap(first->tabs, second->tabs);
    // A single window on each side keeps the slot and only the view changes, which is what consume checks before the
    // next arrange. A tab group is rearranged so every member of the leaf shares the leaf's box.
    if (simple) {
      for (LayoutTarget& target : m_targets) {
        if (target.view == firstView) {
          target.view = secondView;
        } else if (target.view == secondView) {
          target.view = firstView;
        }
      }
      rebuildFlatColumns();
      return true;
    }
    if (m_root != nullptr && m_root->areaW > 0 && m_root->areaH > 0 && m_config != nullptr) {
      arrangeArea({.x = m_root->areaX, .y = m_root->areaY, .width = m_root->areaW, .height = m_root->areaH});
    } else {
      rebuildFlatColumns();
    }
    return true;
  }

  // Public Layout interface
  int DwindleLayout::columnOf(const View* view) const {
    if (view == nullptr) {
      return -1;
    }
    for (size_t i = 0; i < m_flatColumns.size(); ++i) {
      if (std::ranges::find(m_flatColumns[i].views, view) != m_flatColumns[i].views.end()) {
        return static_cast<int>(i);
      }
    }
    return -1;
  }

  int DwindleLayout::rowOf(const View* view) const {
    const int column = columnOf(view);
    if (column < 0) {
      return 0;
    }
    const std::vector<View*>& views = m_flatColumns[static_cast<size_t>(column)].views;
    const auto it = std::ranges::find(views, view);
    return it == views.end() ? 0 : static_cast<int>(it - views.begin());
  }

  LayoutCapture DwindleLayout::captureState() const {
    auto snapshot = std::make_shared<DwindleSnapshot>();
    LayoutCapture capture{.snapshot = snapshot, .members = {}};
    const auto saveNode = [&capture](auto&& self, const Node* node) -> std::unique_ptr<DwindleSnapshot::SavedNode> {
      if (node == nullptr) {
        return nullptr;
      }
      auto saved = std::make_unique<DwindleSnapshot::SavedNode>();
      saved->type = node->type;
      saved->ratio = node->ratio;
      saved->locked = node->locked;
      if (node->type == Node::Leaf) {
        for (View* view : node->views) {
          const auto id = static_cast<LayoutMemberId>(capture.members.size());
          capture.members.push_back({.id = id, .view = view});
          saved->leafMembers.push_back(id);
        }
        saved->tabbed = node->tabs.tabbed();
        saved->active = node->tabs.active();
        saved->bar = node->tabs.bar();
      } else {
        saved->left = self(self, node->left.get());
        saved->right = self(self, node->right.get());
      }
      return saved;
    };
    snapshot->root = saveNode(saveNode, m_root.get());
    snapshot->members = capture.members.size();
    saveMaximized(*snapshot, capture.members);
    return capture;
  }

  bool DwindleLayout::restoreState(const LayoutSnapshot& base, std::span<const LayoutMember> members) {
    const auto* snapshot = dynamic_cast<const DwindleSnapshot*>(&base);
    if (snapshot == nullptr || m_root != nullptr) {
      return false;
    }
    const std::optional<std::vector<View*>> resolved = resolveLayoutMembers(snapshot->memberCount(), members);
    if (!resolved) {
      return false;
    }

    const auto restoreNode =
        [&resolved](auto&& self, const DwindleSnapshot::SavedNode* saved, Node* parent) -> std::unique_ptr<Node> {
      if (saved == nullptr) {
        return nullptr;
      }
      if (saved->type == Node::Leaf) {
        auto node = std::make_unique<Node>();
        node->type = Node::Leaf;
        node->parent = parent;
        for (const LayoutMemberId id : saved->leafMembers) {
          View* view = (*resolved)[static_cast<size_t>(id)];
          if (view != nullptr) {
            node->views.push_back(view);
          }
        }
        if (node->views.empty()) {
          return nullptr;
        }
        if (saved->tabbed) {
          node->tabs.setTabbed(true, node->views.size());
          node->tabs.select(saved->active, node->views.size());
          node->tabs.setBar(saved->bar);
        }
        return node;
      }

      auto node = std::make_unique<Node>();
      node->type = saved->type;
      node->parent = parent;
      node->ratio = saved->ratio;
      node->locked = saved->locked;
      node->left = self(self, saved->left.get(), node.get());
      node->right = self(self, saved->right.get(), node.get());
      if (node->left == nullptr) {
        if (node->right != nullptr) {
          node->right->parent = parent;
        }
        return std::move(node->right);
      }
      if (node->right == nullptr) {
        node->left->parent = parent;
        return std::move(node->left);
      }
      return node;
    };

    m_root = restoreNode(restoreNode, snapshot->root.get(), nullptr);
    restoreMaximized(*snapshot, members);
    m_targets.clear();
    rebuildFlatColumns();
    return true;
  }

  void DwindleLayout::insertView(View* view, int columnIndex) {
    if (view == nullptr || findNode(view) != nullptr) {
      return;
    }
    if (m_root == nullptr) {
      auto node = std::make_unique<Node>();
      node->type = Node::Leaf;
      setSoleView(node.get(), view);
      m_root = std::move(node);
      rebuildFlatColumns();
      return;
    }
    const int count = static_cast<int>(m_flatColumns.size());
    const int gap = std::clamp(columnIndex, 0, count);
    if (gap == 0) {
      splitLeaf(nodeAtFlatIndex(0), view, Node::AutoSplit, /*newFirst=*/true);
    } else {
      splitLeaf(nodeAtFlatIndex(gap - 1), view, Node::AutoSplit, /*newFirst=*/false);
    }
    rebuildFlatColumns();
  }

  void DwindleLayout::insertViewToward(View* view, int columnIndex, double cx, double cy) {
    const int gap = std::clamp(columnIndex, 0, static_cast<int>(m_flatColumns.size()));
    Node* target = gap > 0 ? nodeAtFlatIndex(gap - 1) : nullptr;
    if (view == nullptr || findNode(view) != nullptr || target == nullptr || target->areaW <= 0 || target->areaH <= 0) {
      insertView(view, columnIndex);
      return;
    }
    splitLeafToward(target, view, cx, cy);
    rebuildFlatColumns();
  }

  void DwindleLayout::splitLeafToward(Node* target, View* view, double cx, double cy) {
    // Same rule arrangeNode applies when it resolves the AutoSplit below.
    const bool horizontal = target->areaW >= target->areaH;
    const bool newFirst =
        horizontal ? cx < target->areaX + (target->areaW / 2.0) : cy < target->areaY + (target->areaH / 2.0);
    splitLeaf(target, view, Node::AutoSplit, newFirst);
  }

  void DwindleLayout::insertViewIntoColumn(View* view, int columnIndex, int rowIndex) {
    if (view == nullptr || findNode(view) != nullptr) {
      return;
    }
    if (m_root == nullptr) {
      auto node = std::make_unique<Node>();
      node->type = Node::Leaf;
      setSoleView(node.get(), view);
      m_root = std::move(node);
      rebuildFlatColumns();
      return;
    }
    const int count = static_cast<int>(m_flatColumns.size());
    Node* target = nodeAtFlatIndex(std::clamp(columnIndex, 0, count - 1));
    if (target != nullptr && target->type == Node::Leaf && target->tabs.tabbed()) {
      const size_t at = std::min(static_cast<size_t>(std::max(rowIndex, 0)), target->views.size());
      target->views.insert(target->views.begin() + static_cast<std::ptrdiff_t>(at), view);
      target->tabs.rowInserted(at, target->views.size());
    } else if (target != nullptr && target->type == Node::Leaf) {
      splitLeaf(target, view, Node::AutoSplit, /*newFirst=*/false);
    }
    rebuildFlatColumns();
  }

  bool DwindleLayout::consume(View* view, int direction) { return consumeOnAxis(view, true, direction); }

  bool DwindleLayout::expel(View* view, int direction) { return expelOnAxis(view, true, direction); }

  bool DwindleLayout::consumeOnAxis(View* view, bool horizontal, int direction) {
    Node* node = findNode(view);
    if ((direction != -1 && direction != 1) || node == nullptr) {
      return false;
    }
    // An untabbed tile becomes a group so the neighbor can join it. No neighbor leaves the tile untabbed.
    const bool wasTabbed = node->tabs.tabbed();
    if (!wasTabbed && !setTabbed(view, true)) {
      return false;
    }
    if (absorbNeighbor(node, horizontal, direction, /*shownOnly=*/false)) {
      return true;
    }
    if (!wasTabbed) {
      setTabbed(view, false);
    }
    return false;
  }

  bool DwindleLayout::expelOnAxis(View* view, bool horizontal, int direction) {
    Node* node = findNode(view);
    if ((direction != -1 && direction != 1) || node == nullptr) {
      return false;
    }
    // A plain tile has nothing to expel. consume-or-expel then pulls the neighbor in. A group of one does the same.
    if (!node->tabs.tabbed() || node->views.size() <= 1) {
      return false;
    }
    return extractTab(node, view, horizontal, direction);
  }

  bool DwindleLayout::consumeFrom(View* view, int direction) {
    Node* node = findNode(view);
    if (node == nullptr || !node->tabs.tabbed()) {
      return false;
    }
    // The neighbor may itself be a group. Pull the tab it is showing, and leave the rest of that tile.
    return absorbNeighbor(node, true, direction, /*shownOnly=*/true);
  }

  bool DwindleLayout::moveViewVertical(View* view, int direction) { return moveView(view, false, direction); }

  bool DwindleLayout::toggleSplit(View* view) {
    Node* node = findNode(view);
    if (node == nullptr || node->parent == nullptr) {
      return false;
    }
    Node* parent = node->parent;
    const bool horizontal =
        parent->type == Node::AutoSplit ? parent->areaW >= parent->areaH : parent->type == Node::HSplit;
    parent->type = horizontal ? Node::VSplit : Node::HSplit;
    parent->locked = true;
    return true;
  }

  bool DwindleLayout::moveView(View* view, bool horizontal, int direction) {
    Node* node = findNode(view);
    if ((direction != -1 && direction != 1) || node == nullptr || node->parent == nullptr) {
      return false;
    }
    const wlr_box content{.x = m_root->areaX, .y = m_root->areaY, .width = m_root->areaW, .height = m_root->areaH};
    if (content.width <= 0 || content.height <= 0 || node->areaW <= 0 || node->areaH <= 0) {
      return false;
    }

    // Toward a lone sibling across the parent's own split, the two tiles trade sides. A tab group is that tile.
    Node* parent = node->parent;
    const bool first = parent->left.get() == node;
    const Node* sibling = first ? parent->right.get() : parent->left.get();
    if (parent->type == (horizontal ? Node::HSplit : Node::VSplit)
        && first == (direction > 0)
        && sibling != nullptr
        && sibling->type == Node::Leaf) {
      std::swap(parent->left, parent->right);
      parent->ratio = 0.5;
      arrangeArea(content);
      return true;
    }

    // The first pixel across the gap from the middle of the edge the tile leaves through. Outside the content area
    // there is no tile to enter, and the caller falls back to its output or workspace action.
    const int gap = m_config->totalGap;
    double focalX = node->areaX + (node->areaW / 2.0);
    double focalY = node->areaY + (node->areaH / 2.0);
    if (horizontal) {
      focalX = direction < 0 ? node->areaX - gap - 1 : node->areaX + node->areaW + gap;
    } else {
      focalY = direction < 0 ? node->areaY - gap - 1 : node->areaY + node->areaH + gap;
    }
    if (focalX < content.x
        || focalX >= content.x + content.width
        || focalY < content.y
        || focalY >= content.y + content.height) {
      return false;
    }

    // The leaf leaves its split, which hands its area back to its sibling, and splits the tile it enters. detachNode
    // frees the leaf, so the windows and their tab state are copied first and put back on the new leaf.
    std::vector<View*> members = node->views;
    const TabState tabs = node->tabs;
    detachNode(node);
    arrangeArea(content);
    View* entered = nullptr;
    double nearest = std::numeric_limits<double>::infinity();
    for (const LayoutTarget& target : m_targets) {
      const double dx = std::max({target.x - focalX, 0.0, focalX - (target.x + target.width - 1)});
      const double dy = std::max({target.y - focalY, 0.0, focalY - (target.y + target.height - 1)});
      if (const double distance = (dx * dx) + (dy * dy); distance < nearest) {
        nearest = distance;
        entered = target.view;
      }
    }
    Node* home = findNode(entered);
    if (home == nullptr || home->type != Node::Leaf) {
      home = nodeAtFlatIndex(0);
    }
    if (home == nullptr) {
      auto restored = std::make_unique<Node>();
      restored->type = Node::Leaf;
      restored->views = std::move(members);
      restored->tabs = tabs;
      m_root = std::move(restored);
      rebuildFlatColumns();
      return true;
    }
    splitLeafToward(home, view, focalX, focalY);
    if (Node* placed = findNode(view)) {
      placed->views = std::move(members);
      placed->tabs = tabs;
    }
    arrangeArea(content);
    return true;
  }

  bool DwindleLayout::swapViews(View* a, View* b) {
    Node* first = findNode(a);
    Node* second = findNode(b);
    // The next and previous windows in layout order are the adjacent tabs when both sit in one group. Swapping the
    // leaves would be a no-op, so the tabs trade places instead. Directional swaps never ask this: a hidden tab is
    // not a neighbor on screen.
    if (first != nullptr && first == second) {
      if (!first->tabs.tabbed() || a == nullptr || a == b) {
        return false;
      }
      const size_t rowA = viewIndex(first, a);
      const size_t rowB = viewIndex(first, b);
      if (rowA >= first->views.size() || rowB >= first->views.size()) {
        return false;
      }
      std::swap(first->views[rowA], first->views[rowB]);
      first->tabs.rowsSwapped(rowA, rowB);
      rebuildFlatColumns();
      return true;
    }
    return swapLeafViews(first, second);
  }

  void DwindleLayout::removeView(View* view) {
    Node* node = findNode(view);
    if (node == nullptr) {
      return;
    }
    const size_t index = viewIndex(node, view);
    if (index >= node->views.size()) {
      return;
    }
    node->views.erase(node->views.begin() + static_cast<std::ptrdiff_t>(index));
    if (node->tabs.tabbed()) {
      node->tabs.rowErased(index, node->views.size());
    }
    if (node->views.empty()) {
      detachNode(node);
    }
    if (view == m_maximized) {
      m_maximized = nullptr;
    }
    std::erase_if(m_targets, [view](const LayoutTarget& t) { return t.view == view; });
    rebuildFlatColumns();
  }

  void DwindleLayout::moveColumn(int from, int to) {
    const int count = static_cast<int>(m_flatColumns.size());
    if (from < 0 || from >= count) {
      return;
    }
    const int destination = std::clamp(to, 0, count - 1);
    if (from == destination) {
      return;
    }
    Node* a = nodeAtFlatIndex(from);
    Node* b = nodeAtFlatIndex(destination);
    swapLeafViews(a, b);
  }

  void DwindleLayout::arrange(const wlr_box& usable) {
    setMaximizedArea(usable);
    arrangeArea(contentArea(usable));
  }

  void DwindleLayout::arrangeArea(const wlr_box& area) {
    m_targets.clear();
    if (m_root != nullptr) {
      arrangeNode(m_root.get(), area);
    }
    rebuildFlatColumns();
  }

  Layout::InitialSize DwindleLayout::initialSize(
      const wlr_box& usable, bool /*wantMaximize*/, std::optional<double> /*ruleExtent*/,
      std::optional<int> /*ruleExtentPx*/, const View* splitAnchor
  ) const {
    const wlr_box content = contentArea(usable);
    // Scrolling extents do not affect a splitting layout. The first leaf owns the whole area.
    if (m_flatColumns.empty()) {
      return {.width = content.width, .height = content.height};
    }
    // A focused insert splits the anchor leaf. Without a tiled anchor, the caller appends and splits the last leaf.
    const Node* target = findNode(splitAnchor);
    if (target == nullptr || target->type != Node::Leaf) {
      target = nodeAtFlatIndex(static_cast<int>(m_flatColumns.size()) - 1);
    }
    const int width = target != nullptr && target->areaW > 0 ? target->areaW : content.width;
    const int height = target != nullptr && target->areaH > 0 ? target->areaH : content.height;
    const auto half = [gap = m_config->totalGap](int span) {
      return std::max(1, static_cast<int>(std::lround(0.5 * span)) - gap / 2);
    };
    if (width >= height) {
      return {.width = half(width), .height = height};
    }
    return {.width = width, .height = half(height)};
  }

  wlr_box DwindleLayout::targetBox(const View* view) const {
    wlr_box box{};
    if (maximizedBox(view, box)) {
      return box;
    }
    const auto it = std::ranges::find_if(m_targets, [view](const LayoutTarget& t) { return t.view == view; });
    if (it == m_targets.end()) {
      return {};
    }
    return {.x = it->x, .y = it->y, .width = it->width, .height = it->height};
  }

  int DwindleLayout::leafIndexAt(double cx, double cy) const {
    for (int i = 0; i < static_cast<int>(m_targets.size()); ++i) {
      const LayoutTarget& t = m_targets[i];
      if (cx >= t.x && cx < t.x + t.width && cy >= t.y && cy < t.y + t.height) {
        return i;
      }
    }
    return -1;
  }

  View* DwindleLayout::viewAt(double cx, double cy, const View* exclude) const {
    for (const LayoutTarget& target : m_targets) {
      if (target.view == nullptr || target.view == exclude) {
        continue;
      }
      if (cx >= target.x && cx < target.x + target.width && cy >= target.y && cy < target.y + target.height) {
        return target.view;
      }
    }
    return nullptr;
  }

  wlr_box DwindleLayout::targetBoxByIndex(int index) const {
    if (index < 0 || index >= static_cast<int>(m_targets.size())) {
      return {};
    }
    const LayoutTarget& t = m_targets[static_cast<size_t>(index)];
    return {.x = t.x, .y = t.y, .width = t.width, .height = t.height};
  }

  std::optional<View*> DwindleLayout::focusHorizontalLeaf(const View* view, int direction) const {
    const std::vector<LayoutTarget> shown = shownTargets();
    return umbriel::directionalNeighbor(shown.empty() ? m_targets : shown, view, true, direction);
  }

  std::optional<View*> DwindleLayout::focusVerticalLeaf(const View* view, int direction) const {
    const std::vector<LayoutTarget> shown = shownTargets();
    return umbriel::directionalNeighbor(shown.empty() ? m_targets : shown, view, false, direction);
  }

  std::vector<View*> DwindleLayout::focusPeers(const View* from, const View* target) const {
    const Node* source = findNode(from);
    const Node* destination = findNode(target);
    if (source == nullptr || destination == nullptr || source == destination) {
      return {};
    }

    // Ancestors of the source leaf, root included.
    std::vector<const Node*> sourceChain;
    for (const Node* node = source; node != nullptr; node = node->parent) {
      sourceChain.push_back(node);
    }

    // Climb from the destination until its parent is the split the move
    // crossed; that subtree is the group the move entered.
    const Node* crossed = destination;
    while (crossed->parent != nullptr && std::ranges::find(sourceChain, crossed->parent) == sourceChain.end()) {
      crossed = crossed->parent;
    }

    std::vector<View*> peers;
    std::vector<const Node*> stack{crossed};
    while (!stack.empty()) {
      const Node* node = stack.back();
      stack.pop_back();
      if (node->type == Node::Leaf) {
        // The window the leaf is showing. A hidden tab shares its box and is not a place focus can land.
        if (View* shown = leafShown(node)) {
          peers.push_back(shown);
        }
        continue;
      }
      if (node->right != nullptr) {
        stack.push_back(node->right.get());
      }
      if (node->left != nullptr) {
        stack.push_back(node->left.get());
      }
    }
    return peers;
  }

  bool DwindleLayout::cycleWidth(int columnIndex, int direction) {
    // Each step reads the splits afresh: applying a fraction can move outer splits, which the cached products miss.
    return cycleFractionPreset(
        m_config->extentPresets, widthFraction(columnIndex), direction,
        [&](double fraction) { return setWidthFraction(columnIndex, fraction); },
        [&] { return widthFraction(columnIndex); }
    );
  }

  bool DwindleLayout::toggleFullWidth(int columnIndex) { return toggleMaximizedColumn(columnIndex); }

  bool DwindleLayout::isFullWidth(int columnIndex) const { return isMaximizedColumn(columnIndex); }

  bool DwindleLayout::setWidthFraction(int columnIndex, double fraction) {
    if (!applyFraction(splits(nodeAtFlatIndex(columnIndex), Node::HSplit), fraction)) {
      return false;
    }
    m_maximized = nullptr;
    return true;
  }

  void DwindleLayout::clearFullWidthState(int columnIndex) { clearMaximizedColumn(columnIndex); }

  double DwindleLayout::widthFraction(int columnIndex) const {
    const std::vector<Split> axisSplits = splits(nodeAtFlatIndex(columnIndex), Node::HSplit);
    if (axisSplits.empty()) {
      return 1.0;
    }
    double fraction = 1.0;
    for (const Split& split : axisSplits) {
      fraction *= splitShare(split);
    }
    return fraction;
  }

  double DwindleLayout::heightFraction(const View* view) const {
    const std::vector<Split> axisSplits = splits(findNode(view), Node::VSplit);
    if (axisSplits.empty()) {
      return 1.0;
    }
    double fraction = 1.0;
    for (const Split& split : axisSplits) {
      fraction *= splitShare(split);
    }
    return fraction;
  }

  bool DwindleLayout::setHeightFraction(View* view, double fraction) {
    if (!applyFraction(splits(findNode(view), Node::VSplit), fraction)) {
      return false;
    }
    m_maximized = nullptr;
    return true;
  }

  // Drag-and-drop directional insertion
  void DwindleLayout::insertViewSplitOnView(View* newView, View* targetView, uint32_t edge) {
    if (newView == nullptr || findNode(newView) != nullptr) {
      return;
    }
    Node* target = findNode(targetView);
    if (target == nullptr || target->type != Node::Leaf) {
      return;
    }
    if (edge == 0) {
      splitLeaf(target, newView, Node::AutoSplit, /*newFirst=*/false);
      rebuildFlatColumns();
      return;
    }
    const bool horizontal = (edge & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT)) != 0;
    const bool newFirst = (edge & (WLR_EDGE_LEFT | WLR_EDGE_TOP)) != 0;
    splitLeaf(target, newView, horizontal ? Node::HSplit : Node::VSplit, newFirst);
    target->locked = true;
    rebuildFlatColumns();
  }

  // Interactive resize
  DwindleLayout::Node* DwindleLayout::boundaryNode(const View* view, uint32_t edge) const {
    Node* node = findNode(view);
    if (node == nullptr) {
      return nullptr;
    }
    // LEFT/RIGHT edges ride a horizontal split; TOP/BOTTOM ride a vertical one.
    // LEFT/TOP mean the view sits in the split's second (right/bottom) child.
    const bool wantHorizontal = (edge & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT)) != 0;
    const bool wantSecond = (edge & (WLR_EDGE_LEFT | WLR_EDGE_TOP)) != 0;
    Node* current = node;
    while (current->parent != nullptr) {
      Node* parent = current->parent;
      const bool horizontal = parent->type == Node::HSplit;
      if (horizontal == wantHorizontal) {
        const bool second = parent->right.get() == current;
        if (second == wantSecond) {
          return parent;
        }
      }
      current = parent;
    }
    return nullptr;
  }

  uint32_t DwindleLayout::resizableEdges(const View* view) const {
    uint32_t edges = 0;
    for (const uint32_t edge : {WLR_EDGE_LEFT, WLR_EDGE_RIGHT, WLR_EDGE_TOP, WLR_EDGE_BOTTOM}) {
      if (boundaryNode(view, edge) != nullptr) {
        edges |= edge;
      }
    }
    return edges;
  }

  bool DwindleLayout::resizeBoundary(const View* view, uint32_t edge, double* outRatio, double* outSpan) const {
    Node* parent = boundaryNode(view, edge);
    if (parent == nullptr) {
      return false;
    }
    const bool horizontal = parent->type == Node::HSplit;
    const double span = horizontal ? parent->areaW : parent->areaH;
    if (span <= 0) {
      return false;
    }
    if (outRatio != nullptr) {
      *outRatio = parent->ratio;
    }
    if (outSpan != nullptr) {
      *outSpan = span;
    }
    return true;
  }

  bool DwindleLayout::setResizeBoundary(View* view, uint32_t edge, double ratio) {
    Node* parent = boundaryNode(view, edge);
    if (parent == nullptr) {
      return false;
    }
    parent->ratio = std::clamp(ratio, 0.05, 0.95);
    return true;
  }

  namespace {

    // Layout-owned resize session: nudges the split ratios behind the grabbed
    // horizontal/vertical edges by (delta / boundary span).
    class DwindleResizeGrab : public ResizeGrab {
    public:
      DwindleResizeGrab(
          DwindleLayout* layout, View* view, bool hActive, uint32_t hEdge, double hRatio, double hSpan, bool vActive,
          uint32_t vEdge, double vRatio, double vSpan
      )
          : m_layout(layout), m_view(view), m_hActive(hActive), m_hEdge(hEdge), m_hRatio(hRatio), m_hSpan(hSpan),
            m_vActive(vActive), m_vEdge(vEdge), m_vRatio(vRatio), m_vSpan(vSpan) {}

      void applyDelta(double dx, double dy, const wlr_box& /*usable*/) override {
        if (m_hActive && m_hSpan > 0) {
          m_layout->setResizeBoundary(m_view, m_hEdge, m_hRatio + dx / m_hSpan);
        }
        if (m_vActive && m_vSpan > 0) {
          m_layout->setResizeBoundary(m_view, m_vEdge, m_vRatio + dy / m_vSpan);
        }
      }

      const Layout* ownerLayout() const override { return m_layout; }

    private:
      DwindleLayout* m_layout;
      View* m_view;
      bool m_hActive;
      uint32_t m_hEdge;
      double m_hRatio;
      double m_hSpan;
      bool m_vActive;
      uint32_t m_vEdge;
      double m_vRatio;
      double m_vSpan;
    };

  } // namespace

  uint32_t DwindleLayout::resizeEdgesAt(const View* view, double cx, double cy) const {
    const wlr_box box = targetBox(view);
    if (box.width <= 0 || box.height <= 0) {
      return 0;
    }
    return sanitizeResizeEdges(view, resizeEdgesForPoint(box, cx, cy));
  }

  uint32_t DwindleLayout::sanitizeResizeEdges(const View* view, uint32_t edges) const {
    return edges & resizableEdges(view);
  }

  std::unique_ptr<ResizeGrab> DwindleLayout::beginResize(View* view, uint32_t edges, const wlr_box& /*usable*/) {
    bool hActive = false;
    bool vActive = false;
    uint32_t hEdge = 0;
    uint32_t vEdge = 0;
    double hRatio = 0;
    double hSpan = 0;
    double vRatio = 0;
    double vSpan = 0;
    double ratio = 0;
    double span = 0;
    if ((edges & WLR_EDGE_LEFT) != 0 && resizeBoundary(view, WLR_EDGE_LEFT, &ratio, &span)) {
      hActive = true;
      hEdge = WLR_EDGE_LEFT;
      hRatio = ratio;
      hSpan = span;
    } else if ((edges & WLR_EDGE_RIGHT) != 0 && resizeBoundary(view, WLR_EDGE_RIGHT, &ratio, &span)) {
      hActive = true;
      hEdge = WLR_EDGE_RIGHT;
      hRatio = ratio;
      hSpan = span;
    }
    if ((edges & WLR_EDGE_TOP) != 0 && resizeBoundary(view, WLR_EDGE_TOP, &ratio, &span)) {
      vActive = true;
      vEdge = WLR_EDGE_TOP;
      vRatio = ratio;
      vSpan = span;
    } else if ((edges & WLR_EDGE_BOTTOM) != 0 && resizeBoundary(view, WLR_EDGE_BOTTOM, &ratio, &span)) {
      vActive = true;
      vEdge = WLR_EDGE_BOTTOM;
      vRatio = ratio;
      vSpan = span;
    }
    if (!hActive && !vActive) {
      return nullptr;
    }
    m_maximized = nullptr;
    return std::make_unique<DwindleResizeGrab>(
        this, view, hActive, hEdge, hRatio, hSpan, vActive, vEdge, vRatio, vSpan
    );
  }

  std::vector<LayoutTarget> DwindleLayout::shownTargets() const {
    std::vector<LayoutTarget> shown;
    for (const LayoutTarget& target : m_targets) {
      if (leafShown(findNode(target.view)) == target.view) {
        shown.push_back(target);
      }
    }
    return shown;
  }

  bool DwindleLayout::absorbNeighbor(Node* node, bool horizontal, int direction, bool shownOnly) {
    if (node == nullptr || !node->tabs.tabbed() || (direction != -1 && direction != 1)) {
      return false;
    }
    View* neighbor = umbriel::directionalNeighbor(shownTargets(), leafShown(node), horizontal, direction);
    Node* destination = findNode(neighbor);
    if (destination == nullptr
        || destination == node
        || destination->type != Node::Leaf
        || destination->views.empty()) {
      return false;
    }
    std::vector<View*> taken;
    if (shownOnly) {
      View* shown = leafShown(destination);
      if (shown == nullptr) {
        return false;
      }
      taken.push_back(shown);
      const size_t index = viewIndex(destination, shown);
      destination->views.erase(destination->views.begin() + static_cast<std::ptrdiff_t>(index));
      if (destination->tabs.tabbed()) {
        destination->tabs.rowErased(index, destination->views.size());
      }
      if (destination->views.empty()) {
        destination->tabs = {};
        detachNode(destination);
      }
    } else {
      for (View* member : destination->views) {
        if (member != nullptr) {
          taken.push_back(member);
        }
      }
      destination->views.clear();
      destination->tabs = {};
      detachNode(destination);
    }
    if (taken.empty()) {
      return false;
    }
    const size_t active = node->views.empty() ? 0 : std::min(node->tabs.active(), node->views.size() - 1);
    size_t at = node->views.size();
    if (m_config != nullptr && m_config->tabs.newTabPosition == NewTabPosition::AfterActive) {
      at = std::min(active + 1, node->views.size());
    }
    node->views.insert(node->views.begin() + static_cast<std::ptrdiff_t>(at), taken.begin(), taken.end());
    for (size_t i = 0; i < taken.size(); ++i) {
      node->tabs.rowInserted(at + i, node->views.size());
    }
    node->tabs.select(active, node->views.size());
    if (m_root != nullptr && m_root->areaW > 0 && m_root->areaH > 0 && m_config != nullptr) {
      arrangeArea({.x = m_root->areaX, .y = m_root->areaY, .width = m_root->areaW, .height = m_root->areaH});
    } else {
      rebuildFlatColumns();
    }
    return true;
  }

  bool DwindleLayout::extractTab(Node* node, View* view, bool horizontal, int direction) {
    if (node == nullptr || view == nullptr || node->views.size() <= 1 || m_root == nullptr || m_config == nullptr) {
      return false;
    }
    const size_t index = viewIndex(node, view);
    if (index >= node->views.size()) {
      return false;
    }
    const wlr_box content{.x = m_root->areaX, .y = m_root->areaY, .width = m_root->areaW, .height = m_root->areaH};
    if (content.width <= 0 || content.height <= 0 || node->areaW <= 0 || node->areaH <= 0) {
      return false;
    }
    node->views.erase(node->views.begin() + static_cast<std::ptrdiff_t>(index));
    if (node->tabs.tabbed()) {
      node->tabs.rowErased(index, node->views.size());
    }
    // The window comes out of the group's own tile. The tiles around the group keep their boxes.
    splitLeaf(node, view, horizontal ? Node::HSplit : Node::VSplit, direction < 0);
    // The chord names the axis, so a portrait tile still splits left and right.
    node->locked = true;
    arrangeArea(content);
    return true;
  }

  bool DwindleLayout::setTabbed(const View* view, bool tabbed) {
    Node* node = findNode(view);
    if (node == nullptr || node->type != Node::Leaf || node->views.empty() || node->tabs.tabbed() == tabbed) {
      return false;
    }
    const size_t index = viewIndex(node, view);
    if (index < node->views.size()) {
      node->tabs.select(index, node->views.size());
    }
    if (!tabbed && node->views.size() > 1) {
      // The group becomes ordinary tiles again: the shown window keeps this leaf, and each other tab splits off it.
      const size_t active = std::min(node->tabs.active(), node->views.size() - 1);
      View* keep = node->views[active];
      std::vector<View*> extras;
      for (size_t i = 0; i < node->views.size(); ++i) {
        if (i != active) {
          extras.push_back(node->views[i]);
        }
      }
      setSoleView(node, keep);
      // The first extra takes the other half of this tile. Further extras split that half, so the shown window is
      // halved once however many tabs the group had.
      Node* side = nullptr;
      for (View* extra : extras) {
        splitLeaf(side != nullptr ? side : findNode(keep), extra, Node::AutoSplit, /*newFirst=*/false);
        side = findNode(extra);
      }
      rebuildFlatColumns();
      return true;
    }
    node->tabs.setTabbed(tabbed, node->views.size());
    rebuildFlatColumns();
    return true;
  }

  bool DwindleLayout::selectTab(const View* view) {
    Node* node = findNode(view);
    if (node == nullptr || !node->tabs.tabbed()) {
      return false;
    }
    const size_t index = viewIndex(node, view);
    if (index >= node->views.size() || !node->tabs.select(index, node->views.size())) {
      return false;
    }
    rebuildFlatColumns();
    return true;
  }

  bool DwindleLayout::insertTab(View* view, int /*column*/, int row, const View* member) {
    Node* node = findNode(member);
    if (view == nullptr || node == nullptr || !node->tabs.tabbed() || findNode(view) != nullptr || row < 0) {
      return false;
    }
    const size_t at = std::min(static_cast<size_t>(row), node->views.size());
    node->views.insert(node->views.begin() + static_cast<std::ptrdiff_t>(at), view);
    node->tabs.rowInserted(at, node->views.size());
    rebuildFlatColumns();
    return true;
  }

  bool DwindleLayout::moveTab(const View* view, int direction) {
    Node* node = findNode(view);
    if (node == nullptr || !node->tabs.tabbed() || (direction != -1 && direction != 1)) {
      return false;
    }
    const int row = static_cast<int>(viewIndex(node, view));
    const int target = row + direction;
    if (target < 0 || target >= static_cast<int>(node->views.size())) {
      return false;
    }
    std::swap(node->views[static_cast<size_t>(row)], node->views[static_cast<size_t>(target)]);
    node->tabs.rowsSwapped(static_cast<size_t>(row), static_cast<size_t>(target));
    rebuildFlatColumns();
    return true;
  }

  bool DwindleLayout::setTabBar(const View* view, std::optional<bool> shown) {
    Node* node = findNode(view);
    if (node == nullptr || !node->tabs.tabbed() || m_config == nullptr) {
      return false;
    }
    const bool current = tabBarShown(*m_config, node->views.size(), node->tabs.bar());
    const bool target = shown.value_or(!current);
    node->tabs.setBar(target);
    rebuildFlatColumns();
    return target != current;
  }

} // namespace umbriel
