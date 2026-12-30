#pragma once

#include "layout/layout.h"
#include "layout/master_areas.h"
#include "layout/master_geometry.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

extern "C" {
#include <wlr/util/box.h>
}

namespace umbriel {

  class View;

  class MasterStackLayout final : public Layout, public TabbedContainers {
  public:
    // An empty stack a drop can start beside the master area: `gap` is the gap index openStack takes (0 before every
    // area, columns().size() after them), `box` where arrange puts the stack once a window joins it.
    struct EmptyStack {
      int gap = 0;
      wlr_box box{};
    };

    LayoutMode mode() const override { return LayoutMode::Master; }

    const std::vector<Column>& columns() const override { return m_columns; }
    int columnOf(const View* view) const override;
    int rowOf(const View* view) const override;
    LayoutCapture captureState() const override;
    bool restoreState(const LayoutSnapshot& base, std::span<const LayoutMember> members) override;

    void insertView(View* view, int columnIndex) override;
    void insertViewIntoColumn(View* view, int columnIndex, int rowIndex) override;
    std::vector<EmptyStack> emptyStacks(const wlr_box& usable) const;
    // Where arrange puts the master area once a window starts it in an empty layout.
    wlr_box emptyMasterBox(const wlr_box& usable) const;
    // Starts the empty stack at gap index `gap` with `view`, which must not be in the layout. False when no empty stack
    // lies there.
    bool openStack(View* view, int gap);
    bool consume(View* view, int direction) override;
    bool expel(View* view, int direction) override;
    bool consumeFrom(View* view, int direction) override;
    bool moveViewVertical(View* view, int direction) override;
    bool swapViews(View* a, View* b) override;
    bool promoteFromStack();
    bool demoteToStack();
    void removeView(View* view) override;
    void moveColumn(int from, int to) override;
    void arrange(const wlr_box& usable) override;

    wlr_box targetBox(const View* view) const override;
    InitialSize initialSize(
        const wlr_box& usable, bool wantMaximized, std::optional<double> ruleExtent, std::optional<int> ruleExtentPx,
        const View* /*splitAnchor*/
    ) const override;
    std::optional<View*> focusHorizontalLeaf(const View* view, int direction) const override;
    std::optional<View*> focusVerticalLeaf(const View* view, int direction) const override;

    bool cycleWidth(int columnIndex, int direction) override;
    bool toggleFullWidth(int columnIndex) override;
    bool isFullWidth(int columnIndex) const override;
    bool setWidthFraction(int columnIndex, double fraction) override;
    void clearFullWidthState(int columnIndex) override;
    double widthFraction(int columnIndex) const override;
    double heightFraction(const View* view) const override;
    bool setHeightFraction(View* view, double fraction) override;

    uint32_t resizeEdgesAt(const View* view, double cx, double cy) const override;
    uint32_t sanitizeResizeEdges(const View* view, uint32_t edges) const override;
    double sizeDifferencePerTravel(uint32_t edge) const override;
    std::unique_ptr<ResizeGrab> beginResize(View* view, uint32_t edges, const wlr_box& usable) override;
    std::unique_ptr<ResizeGrab>
    beginSplitResize(View* view, uint32_t preferred, uint32_t opposite, const wlr_box& usable) override;

    TabbedContainers* tabbedContainers() override { return this; }
    bool setTabbed(const View* view, bool tabbed) override;
    bool selectTab(const View* view) override;
    bool insertTab(View* view, int column, int row, const View* member) override;
    bool moveTab(const View* view, int direction) override;
    bool setTabBar(const View* view, std::optional<bool> shown) override;

  private:
    std::unique_ptr<ResizeGrab> beginResize(View* view, uint32_t edges, const wlr_box& usable, bool useLogicalSizes);
    MasterRules rules() const;
    MasterGeometry geometry(const wlr_box& usable) const;
    double masterFrac() const;
    bool masterIsCenter() const { return rules().center(); }
    // Targets other than hidden tabs, which share the box of the tab on show and would otherwise tie with it.
    std::vector<LayoutTarget> visibleTargets() const;
    // The size a window joining `area` gets from the area's `box`, matching what arrange will assign.
    InitialSize joiningSize(const MasterArea& area, const wlr_box& box, int gap) const;
    void arrangeArea(const MasterArea& area, const wlr_box& box, int gap);
    uint32_t resizableEdges(const View* view) const;
    // Exports the areas as columns; every change to them ends here.
    void rebuildColumns();

    MasterAreas m_areas;
    double m_masterFrac = -1.0;
    std::vector<Column> m_columns;
    std::vector<LayoutTarget> m_targets;
    // True between a structural change and the arrange that re-sizes the rows: m_targets still hold the old boxes.
    bool m_geometryStale = true;
  };

} // namespace umbriel
