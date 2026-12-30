#pragma once

#include "layout/column_stack.h"
#include "layout/layout.h"
#include "layout/scrolling_snapshot.h"
#include "layout/strip_geometry.h"
#include "layout/strip_scroll.h"

#include <array>
#include <optional>
#include <vector>

struct wlr_box;

namespace umbriel {

  class View;

  // Public width/X names refer to the primary scroll axis and height to the cross axis. Horizontal layouts map
  // primary/cross to X/Y, vertical layouts to Y/X.

  class ScrollingLayout : public Layout, public TabbedContainers {
  public:
    LayoutMode mode() const override { return LayoutMode::Scrolling; }

    const std::vector<Column>& columns() const override { return m_columns; }
    int columnOf(const View* view) const override;
    int rowOf(const View* view) const override;
    LayoutCapture captureState() const override;
    LayoutCapture captureStateForViewport(int viewportPrimary) const;
    bool restoreState(const LayoutSnapshot& base, std::span<const LayoutMember> members) override;
    // Structural replay records a surviving lane anchor. Once focus has
    // settled, restore its viewport position using the returned output's
    // current logical extent. Exact raw offsets are used only when geometry is
    // known to be unchanged.
    void restoreSnapshotViewport(const LayoutSnapshot& base, int viewportPrimary, bool geometryUnchanged);
    double scroll() const { return m_scroll.offset(); }
    int columnX(int columnIndex, int viewportPrimary) const { return strip(viewportPrimary).x(columnIndex); }
    int columnWidth(int columnIndex, int viewportPrimary) const { return strip(viewportPrimary).width(columnIndex); }
    // The fraction a width step starts from: the stored one, or the width a client size hint holds the column at, so
    // steps past the hint do not pile up in the stored fraction and stall the steps back.
    double steppableWidthFraction(int columnIndex, int viewportPrimary) const;
    bool setWidthFromPixels(int columnIndex, int viewportPrimary, int width);
    // The column's own maximize survives a fullscreen or edge-maximized view covering it (see layout/client_maximize).
    bool widthMaximized(int columnIndex) const;
    bool isFullWidth(int columnIndex) const override;
    bool isUnderfull(int viewportPrimary) const { return strip(viewportPrimary).total() < viewportPrimary; }
    int maxScroll(int viewportPrimary) const { return strip(viewportPrimary).maxScroll(); }
    std::array<double, 2> snapScrolls(int columnIndex, int viewportPrimary) const {
      return strip(viewportPrimary).snapScrolls(columnIndex);
    }

    void insertView(View* view, int columnIndex) override;
    void insertViewIntoColumn(View* view, int columnIndex, int rowIndex) override;
    bool consume(View* view, int direction) override;
    bool expel(View* view, int direction) override;
    bool consumeFrom(View* view, int direction) override;
    bool moveViewVertical(View* view, int direction) override;
    bool swapViews(View* a, View* b) override;
    void removeView(View* view) override;
    void moveColumn(int from, int to) override;
    // Set a whole-pixel rest without clamping to the scroll bounds. `centeredRest` preserves an intentional overscroll.
    void setScroll(double scroll, bool centeredRest = false) { m_scroll.set(scroll, centeredRest); }
    // Direct manipulation keeps subpixel travel until the input settles on a rest.
    void setInteractiveScroll(double scroll) { m_scroll.setInteractive(scroll); }
    // Returns true if the presentation needs updating to remove a remainder.
    bool settleScroll() { return m_scroll.settle(); }
    int scrollPresentationBase() const { return m_scroll.presentationBase(); }
    double scrollPresentationOffset() const { return m_scroll.presentationOffset(); }
    double consumeReleasedScrollOffset() { return m_scroll.consumeReleasedOffset(); }
    bool centeredRest() const { return m_scroll.centeredRest(); }
    bool centerColumn(int columnIndex, int viewportPrimary) {
      return m_scroll.centerColumn(strip(viewportPrimary), columnIndex);
    }
    // Clamps the offset into scrollBounds.
    void clampScroll(int viewportPrimary) { m_scroll.clamp(strip(viewportPrimary)); }
    // The range clampScroll keeps the offset inside, for gesture code that damps travel past the strip ends.
    std::array<double, 2> scrollBounds(int viewportPrimary) const { return m_scroll.bounds(strip(viewportPrimary)); }
    void reconcileFocusedColumn(int columnIndex, int viewportPrimary) {
      m_scroll.reconcileFocusedColumn(strip(viewportPrimary), columnIndex);
    }
    // How much to subtract from the scroll offset when `columnIndex` is about
    // to lose its last view. Removing a lane closes the primary-axis space it
    // held. Compensation re-anchors content when that space was hidden toward
    // strip start, while a visible lane closes in place. Call before removeView,
    // while the lane still exists.
    double scrollShiftForColumnRemoval(int columnIndex, int viewportPrimary) const;
    void ensureVisible(int columnIndex, int viewportPrimary) {
      m_scroll.ensureVisible(strip(viewportPrimary), columnIndex);
    }
    // `previousIndex` names where the column sat before it moved.
    void activateColumn(int columnIndex, int viewportPrimary, int previousIndex = -1) {
      m_scroll.activateColumn(strip(viewportPrimary), columnIndex, previousIndex);
    }
    // Notes that the focused column is the one about to leave. Call before the detach, while the closing view still
    // names its column.
    void noteRemovalOfFocusedColumn(int columnIndex) { m_scroll.noteRemovalOfFocusedColumn(columnIndex); }
    // Re-applies the centering policy to a column whose extent just changed.
    void reevaluateColumn(int columnIndex, int viewportPrimary) {
      m_scroll.reevaluateColumn(strip(viewportPrimary), columnIndex);
    }
    // Re-applies it to the survivor of a removed focused column, against the column that took the removed one's place.
    void reevaluateAfterRemoval(int columnIndex, int viewportPrimary) {
      m_scroll.reevaluateAfterRemoval(strip(viewportPrimary), columnIndex);
    }
    void snapVisible(int columnIndex, int viewportPrimary) {
      m_scroll.snapVisible(strip(viewportPrimary), columnIndex);
    }
    // Measure the strip position before the column's extent or the view's constraints change.
    void rememberStripRest(int columnIndex, int viewportPrimary);
    // Snaps a column entering or leaving a viewport-filling state, putting the strip back where it rested before.
    void snapAcrossViewportFill(int columnIndex, int viewportPrimary);
    double scrollAmountToEnsureVisible(int columnIndex, int viewportPrimary) const {
      return m_scroll.travelToActivate(strip(viewportPrimary), columnIndex);
    }
    void arrange(const wlr_box& usable) override;
    wlr_box targetBox(const View* view) const override;
    InitialSize initialSize(
        const wlr_box& usable, bool wantMaximized, std::optional<double> ruleExtent, std::optional<int> ruleExtentPx,
        const View* /*splitAnchor*/
    ) const override;

    bool cycleWidth(int columnIndex, int direction) override;
    bool toggleFullWidth(int columnIndex) override { return toggleFullWidth(columnIndex, std::nullopt); }
    // Only a focused maximize moves the strip. A background unmaximize still ends the saved position.
    bool toggleFullWidth(int columnIndex, std::optional<int> revealViewport);
    bool setWidthFraction(int columnIndex, double fraction) override;
    double maxExtentFraction() const override { return kMaxWideFraction; }
    void clearFullWidthState(int columnIndex) override;
    double widthFraction(int columnIndex) const override;
    double heightFraction(const View* view) const override;
    bool setHeightFraction(View* view, double fraction) override;

    uint32_t resizeEdgesAt(const View* view, double cx, double cy) const override;
    uint32_t sanitizeResizeEdges(const View* view, uint32_t edges) const override;
    // An edge drag also moves an anchored outer strip edge: the tile slides back on release.
    uint32_t sanitizeEdgeDragEdges(const View* /*view*/, uint32_t edges) const override { return edges; }
    std::unique_ptr<ResizeGrab> beginResize(View* view, uint32_t edges, const wlr_box& usable) override;
    std::unique_ptr<ResizeGrab>
    beginSplitResize(View* view, uint32_t preferred, uint32_t opposite, const wlr_box& usable) override;

    bool setRowBoundary(int columnIndex, int upperRow, double upperWeight, double lowerWeight);
    bool setHeightWeight(int columnIndex, int row, double weight);
    bool setTopGapWeight(int columnIndex, double weight);
    bool setBottomGapWeight(int columnIndex, double weight);
    double heightWeight(int columnIndex, int row) const;
    double topGapWeight(int columnIndex) const;
    double bottomGapWeight(int columnIndex) const;

    TabbedContainers* tabbedContainers() override { return this; }
    bool setTabbed(const View* view, bool tabbed) override;
    bool selectTab(const View* view) override;
    bool insertTab(View* view, int column, int row, const View* member) override;
    bool moveTab(const View* view, int direction) override;
    bool setTabBar(const View* view, std::optional<bool> shown) override;
    // Restore the tab groups of a column rebuilt row by row, replacing its initial display mode.
    // False when `tabs` reaches past the column's rows.
    bool adoptTabs(int columnIndex, const ColumnTabs& tabs);

  private:
    StripGeometry strip(int viewportPrimary) const { return {m_columns, *this, viewportPrimary}; }
    bool contains(int columnIndex) const {
      return columnIndex >= 0 && columnIndex < static_cast<int>(m_columns.size());
    }
    Column& at(int columnIndex) { return m_columns[static_cast<size_t>(columnIndex)]; }
    const Column& at(int columnIndex) const { return m_columns[static_cast<size_t>(columnIndex)]; }
    bool vertical() const;
    column_stack::Space stackSpace() const;
    // Stacks the units of a column whose lane starts at `primary` and spans `width`.
    void arrangeColumn(Column& column, int primary, int width, const wlr_box& usable);
    // Targets for the tabs of `group`: every one in `unit`, the group's share of the column, less its bar.
    void pushTabTargets(const Column& column, const TabGroup& group, const wlr_box& unit);

    std::vector<Column> m_columns;
    std::vector<LayoutTarget> m_targets;
    StripScroll m_scroll;
    StripRestore m_restore;
    int m_lastViewportPrimary = 0;
    // Cross extent available during the last arrange, used to preserve existing
    // pixel sizes when a drop converts an outer gap into another stacked view.
    int m_lastAvailableCross = 0;
  };

} // namespace umbriel
