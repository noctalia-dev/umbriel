#pragma once

#include "layout/layout.h"

#include <cstdint>
#include <memory>
#include <vector>

struct wlr_box;

namespace umbriel {

  class View;

  class DwindleLayout : public Layout, public TabbedContainers {
  public:
    struct Node {
      // AutoSplit is a split whose axis follows its area on arrange unless preserve_split or an explicit directional
      // drop locks it. The tree is built before any arrange (Workspace::applyConfig batch-inserts on a fresh layout),
      // so the axis cannot be decided at insertion time without guessing the output's orientation.
      enum Type : uint8_t { Leaf, AutoSplit, HSplit, VSplit };
      Type type = Leaf;
      std::unique_ptr<Node> left;
      std::unique_ptr<Node> right;
      Node* parent = nullptr;
      double ratio = 0.5;
      // A leaf holds one window, or a tab group sharing this tile. The split tree around the leaf is unchanged.
      std::vector<View*> views;
      TabState tabs;
      bool locked = false;
      int areaX = 0;
      int areaY = 0;
      int areaW = 0;
      int areaH = 0;
    };

    LayoutMode mode() const override { return LayoutMode::Dwindle; }

    TabbedContainers* tabbedContainers() override { return this; }
    bool setTabbed(const View* view, bool tabbed) override;
    bool selectTab(const View* view) override;
    bool insertTab(View* view, int column, int row, const View* member) override;
    bool moveTab(const View* view, int direction) override;
    bool setTabBar(const View* view, std::optional<bool> shown) override;

    const std::vector<Column>& columns() const override { return m_flatColumns; }
    int columnOf(const View* view) const override;
    int rowOf(const View* view) const override;
    LayoutCapture captureState() const override;
    bool restoreState(const LayoutSnapshot& base, std::span<const LayoutMember> members) override;

    // Inserts at a gap index: the preceding leaf is split, except gap 0 which splits the first leaf with the new view
    // first.
    void insertView(View* view, int columnIndex) override;
    // insertView, except the split puts the new view on the half of the split leaf facing (cx, cy) in layout
    // coordinates, along the axis an AutoSplit of that leaf resolves to. A leaf not yet arranged keeps insertView's
    // side.
    void insertViewToward(View* view, int columnIndex, double cx, double cy);
    void insertViewIntoColumn(View* view, int columnIndex, int rowIndex) override;
    bool consume(View* view, int direction) override;
    bool expel(View* view, int direction) override;
    // Same as consume and expel, on either axis. `horizontal` false is up and down.
    bool consumeOnAxis(View* view, bool horizontal, int direction);
    bool expelOnAxis(View* view, bool horizontal, int direction);
    // Untabbed, there is no group to pull from, so this leaves the tree alone. A tabbed leaf absorbs the neighbor.
    bool consumeFrom(View* view, int direction) override;
    bool moveViewVertical(View* view, int direction) override;
    // Moves the view's tile out of its split and into the tile across the edge it leaves through. That tile splits
    // along its longer edge and the moved tile takes the half nearer where it came from; the split it left collapses,
    // so tiles it passes through get their area back when it moves on. Toward a lone sibling across the parent's own
    // split, the two trade sides. A tab group is the tile: every tab moves with it and the bar stays. False when no
    // tile lies in that direction.
    bool moveView(View* view, bool horizontal, int direction);
    // Flips the split holding the view's tile between side by side and stacked, keeping its ratio. False for a lone
    // tile. The split is locked, so arrange keeps the flipped direction whatever preserve_split is set to.
    bool toggleSplit(View* view);
    bool swapViews(View* a, View* b) override;
    void removeView(View* view) override;
    void moveColumn(int from, int to) override;
    void arrange(const wlr_box& usable) override;
    wlr_box targetBox(const View* view) const override;

    InitialSize initialSize(
        const wlr_box& usable, bool wantMaximized, std::optional<double> ruleExtent, std::optional<int> ruleExtentPx,
        const View* /*splitAnchor*/
    ) const override;

    int leafIndexAt(double cx, double cy) const;
    // The window whose tile contains the point, skipping `exclude` so a dragged window can land on a tab it shares
    // that tile with. Null when the point misses every tile, or hits only the excluded window.
    View* viewAt(double cx, double cy, const View* exclude) const;
    wlr_box targetBoxByIndex(int index) const;
    std::optional<View*> focusHorizontalLeaf(const View* view, int direction) const override;
    std::optional<View*> focusVerticalLeaf(const View* view, int direction) const override;
    std::vector<View*> focusPeers(const View* from, const View* target) const override;

    // Drag-and-drop: split the target leaf and place the new view on the given
    // WLR edge (0 = default/automatic orientation, new view last).
    void insertViewSplitOnView(View* newView, View* targetView, uint32_t edge);

    // Interactive resize: which edges of the view border an internal split (screen-facing edges are excluded), the
    // current ratio/pixel span of the boundary behind an edge, and a setter for that boundary ratio.
    uint32_t resizableEdges(const View* view) const;
    bool resizeBoundary(const View* view, uint32_t edge, double* outRatio, double* outSpan) const;
    bool setResizeBoundary(View* view, uint32_t edge, double ratio);

    uint32_t resizeEdgesAt(const View* view, double cx, double cy) const override;
    uint32_t sanitizeResizeEdges(const View* view, uint32_t edges) const override;
    std::unique_ptr<ResizeGrab> beginResize(View* view, uint32_t edges, const wlr_box& usable) override;

    bool cycleWidth(int columnIndex, int direction) override;
    bool toggleFullWidth(int columnIndex) override;
    bool isFullWidth(int columnIndex) const override;
    bool setWidthFraction(int columnIndex, double fraction) override;
    void clearFullWidthState(int columnIndex) override;
    double widthFraction(int columnIndex) const override;
    double heightFraction(const View* view) const override;
    bool setHeightFraction(View* view, double fraction) override;

  private:
    struct Split {
      Node* node = nullptr;
      bool first = false;
      double outerProduct = 1.0;
    };

    Node* findNode(const View* view) const;
    Node* nodeAtFlatIndex(int index) const;
    std::vector<Split> splits(Node* node, Node::Type type) const;
    static double splitShare(const Split& split);
    static void setSplitShare(const Split& split, double share);
    bool applyFraction(const std::vector<Split>& splits, double fraction);
    void splitLeaf(Node* node, View* newView, Node::Type split, bool newFirst);
    // Pull the neighbor in `direction` into a tabbed leaf. `shownOnly` takes the tab that neighbor is showing and
    // leaves its other tabs. Otherwise the neighbor's tile is dropped.
    bool absorbNeighbor(Node* node, bool horizontal, int direction, bool shownOnly);
    // Take one window out of a tabbed leaf by splitting that leaf. The new tile is cut from the group's own space,
    // on the side of `direction`, and neighboring tiles stay where they are.
    bool extractTab(Node* node, View* view, bool horizontal, int direction);
    // Targets for the window each leaf is showing. Hidden tabs share that box and are left out.
    std::vector<LayoutTarget> shownTargets() const;
    // Splits an arranged leaf as an AutoSplit, with the new view on the half facing (cx, cy).
    void splitLeafToward(Node* target, View* view, double cx, double cy);
    Node* boundaryNode(const View* view, uint32_t edge) const;
    void arrangeNode(Node* node, const wlr_box& area);
    // Lays the tree out over `area`, the content area arrange() derives from the usable area.
    void arrangeArea(const wlr_box& area);
    void collectColumns(const Node* node);
    bool swapLeafViews(Node* first, Node* second);
    // Refreshes the flat-column cache. Every operation that changes the tree or reassigns a leaf's view must call this
    // before returning: insertView reads the cache to locate its target leaf, so a caller that inserts twice with no
    // arrange() in between would otherwise silently drop the second view.
    void rebuildFlatColumns();
    void detachNode(Node* node);

    std::unique_ptr<Node> m_root;
    mutable std::vector<Column> m_flatColumns;
    mutable std::vector<LayoutTarget> m_targets;
  };

} // namespace umbriel
