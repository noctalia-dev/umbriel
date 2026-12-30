#include "layout/scrolling_resize.h"

#include "config/config.h"
#include "layout/column_stack.h"
#include "layout/scrolling.h"
#include "layout/strip_geometry.h"

#include <algorithm>
#include <cmath>
#include <utility>

extern "C" {
#include <wlr/util/box.h>
}

namespace umbriel {

  namespace {

    using column_stack::kMinHeightWeight;

    // The two extents a boundary splits `pair` into, neither below its floor; the lower one wins where both cannot
    // hold.
    std::pair<double, double> splitUnits(double pair, double upper, double minUpper, double minLower) {
      double lower = pair - upper;
      if (upper < minUpper) {
        upper = minUpper;
        lower = pair - upper;
      }
      if (lower < minLower) {
        lower = minLower;
        upper = pair - lower;
      }
      return {upper, lower};
    }

    // The same for an edge gap beside a unit: the gap can close, and gives way to the unit's minimum.
    std::pair<double, double> splitGapAndUnit(double pair, double gap, double minUnit) {
      gap = std::max(0.0, gap);
      double unit = pair - gap;
      if (unit < minUnit) {
        unit = minUnit;
        gap = pair - unit;
        if (gap < 0.0) {
          gap = 0.0;
          unit = pair;
        }
      }
      return {gap, unit};
    }

    // Holds the state captured at grab start and derives the width fraction and row weights from the pointer delta.
    class ScrollingResizeGrab final : public ResizeGrab {
    public:
      // The dragged boundary between two units of the stack: their first rows, -1 for the column's edge gap there.
      // "Upper" denotes the cross-start side, which is left when vertical.
      struct Boundary {
        int upperRow = -1;
        int lowerRow = -1;
        double upperWeight = 0;
        double lowerWeight = 0;
      };
      // The strip and the grabbed column as the drag began.
      struct Start {
        int column = 0;
        uint32_t edges = 0;
        bool vertical = false;
        bool clearedFullWidth = false;
        double scroll = 0;
        bool centeredRest = false;
        int columnX = 0;
        int primaryPx = 0;
        int stripPrimaryPx = 0;
        Boundary boundary;
      };
      ScrollingResizeGrab(ScrollingLayout& layout, const Start& start)
          : m_layout(layout), m_start(start), m_edges(stripEdges(start.vertical)) {}

      bool unmaximizeOnBegin() const override { return m_start.clearedFullWidth; }

      const Layout* ownerLayout() const override { return &m_layout; }

      void limitToViewport() override { m_maxFraction = 1.0; }

      void closeStartGap() override {
        if ((m_start.edges & m_edges.crossStart) == 0 || m_start.boundary.upperRow >= 0 || !columnExists()) {
          return;
        }
        m_layout.setBottomGapWeight(
            m_start.column, m_layout.bottomGapWeight(m_start.column) + m_layout.topGapWeight(m_start.column)
        );
        m_layout.setTopGapWeight(m_start.column, 0.0);
      }

      void applyDelta(double dx, double dy, const wlr_box& usable) override {
        if (!columnExists()) {
          return;
        }
        // Recompute viewport metrics live each motion so output changes are reflected.
        // Direction itself remains fixed to the value captured at grab start.
        const int edgePad = m_layout.layoutConfig()->edgePad;
        const int viewport = std::max(1, (m_start.vertical ? usable.height : usable.width) - 2 * edgePad);
        const int availableCross = std::max(1, (m_start.vertical ? usable.width : usable.height) - 2 * edgePad);
        const double dPrimary = m_start.vertical ? dy : dx;
        if ((m_start.edges & m_edges.primaryEnd) != 0) {
          resizeColumn(dPrimary, false, viewport);
        } else if ((m_start.edges & m_edges.primaryStart) != 0) {
          resizeColumn(-dPrimary, true, viewport);
        }
        if ((m_start.edges & (m_edges.crossStart | m_edges.crossEnd)) != 0) {
          moveBoundary(m_start.vertical ? dx : dy, availableCross);
        }
      }

    private:
      bool columnExists() const {
        return m_start.column >= 0 && m_start.column < static_cast<int>(m_layout.columns().size());
      }

      // `growth` is how far the dragged edge moved away from the column.
      void resizeColumn(double growth, bool fromStart, int viewport) {
        const int gap = m_layout.layoutConfig()->totalGap;
        // A nonzero offset means a column was centered instead of the strip, so the strip's center does not apply.
        const bool centerUnderfullStrip = m_start.scroll == 0.0
            && m_start.stripPrimaryPx < viewport
            && resolveAxisAlign(m_layout.layoutConfig()->scrolling.underfullStrip, m_start.vertical)
                == AxisAlign::Center;
        if (centerUnderfullStrip) {
          // While the strip fits, its center stays fixed. A boundary extent changes
          // by two pointer pixels for each pixel the centered outer edge moves.
          const double centeredEdgeTravel = static_cast<double>(viewport - m_start.stripPrimaryPx) / 2.0;
          growth = growth <= centeredEdgeTravel ? 2.0 * growth : growth + centeredEdgeTravel;
        }

        // The wide ceiling, not the viewport, bounds interactive growth unless limitToViewport lowered it (same slot
        // arithmetic as StripGeometry::width), and a column that started wider keeps its width. A client minimum floors
        // only within one viewport, as in StripGeometry::width.
        const PrimaryLimits limits =
            primaryLimits(m_layout.columns()[static_cast<size_t>(m_start.column)], m_layout, m_start.vertical);
        const int minimum =
            std::min(std::max(static_cast<int>(std::lround(0.15 * viewport)), limits.minimum), viewport);
        int maximum = std::max(m_layout.fractionalWidth(viewport, m_maxFraction), m_start.primaryPx);
        if (limits.maximum > 0) {
          maximum = std::min(maximum, limits.maximum);
        }
        const int extent =
            std::clamp(m_start.primaryPx + static_cast<int>(std::lround(growth)), minimum, std::max(minimum, maximum));
        m_layout.setWidthFraction(
            m_start.column, static_cast<double>(extent + gap) / static_cast<double>(viewport + gap)
        );

        if (centerUnderfullStrip) {
          // Once the strip outgrows the viewport by its start, its end stays at the viewport's end so the dragged edge
          // keeps following the pointer.
          m_layout.setScroll(fromStart ? m_layout.maxScroll(viewport) : 0.0);
          return;
        }
        const int shift = m_layout.columnX(m_start.column, viewport) - m_start.columnX;
        const int grown = fromStart ? extent - m_start.primaryPx : 0;
        m_layout.setScroll(m_start.scroll + static_cast<double>(shift + grown), m_start.centeredRest);
      }

      void moveBoundary(double travel, int availableCross) {
        const Column& column = m_layout.columns()[static_cast<size_t>(m_start.column)];
        // A tab group is one unit of the stack, so the stack counts units and the boundary sits between units.
        const int unitCount = static_cast<int>(column.tabs.unitCount(column.views.size()));
        const int gapsTotal = std::max(0, unitCount - 1) * m_layout.layoutConfig()->totalGap;
        const int stack = std::max(unitCount, availableCross - gapsTotal);
        if (stack <= 0) {
          return;
        }
        const double totalWeight = column_stack::totalWeight(column);
        const auto minUnitWeight = [&](int row) {
          const int minimum = column_stack::unitMinCross(column, static_cast<size_t>(row), m_layout, m_start.vertical);
          return std::max(kMinHeightWeight, static_cast<double>(minimum) / stack * totalWeight);
        };
        const Boundary& start = m_start.boundary;
        const double pair = std::max(kMinHeightWeight, start.upperWeight + start.lowerWeight);
        const double delta = travel / static_cast<double>(stack) * totalWeight;

        if (start.upperRow < 0 && start.lowerRow >= 0) {
          const auto [gap, unit] = splitGapAndUnit(pair, start.upperWeight + delta, minUnitWeight(start.lowerRow));
          m_layout.setTopGapWeight(m_start.column, gap);
          m_layout.setHeightWeight(m_start.column, start.lowerRow, unit);
        } else if (start.lowerRow < 0 && start.upperRow >= 0) {
          const auto [gap, unit] = splitGapAndUnit(pair, start.lowerWeight - delta, minUnitWeight(start.upperRow));
          m_layout.setHeightWeight(m_start.column, start.upperRow, unit);
          m_layout.setBottomGapWeight(m_start.column, gap);
        } else if (start.upperRow >= 0 && start.lowerRow >= 0) {
          const auto [upper, lower] =
              splitUnits(pair, start.upperWeight + delta, minUnitWeight(start.upperRow), minUnitWeight(start.lowerRow));
          m_layout.setRowBoundary(m_start.column, start.upperRow, upper, lower);
        }
      }

      ScrollingLayout& m_layout;
      Start m_start;
      StripEdges m_edges;
      double m_maxFraction = kMaxWideFraction;
    };

    // The boundary dragged lies between the unit holding row `row`, which may be a tab group, and the unit or edge gap
    // beside it.
    ScrollingResizeGrab::Boundary
    grabbedBoundary(const ScrollingLayout& layout, int columnIndex, int row, bool startEdge) {
      const Column& column = layout.columns()[static_cast<size_t>(columnIndex)];
      const auto start = static_cast<int>(column.tabs.unitStart(static_cast<size_t>(row)));
      ScrollingResizeGrab::Boundary boundary;
      if (startEdge) {
        boundary.upperRow = start > 0 ? static_cast<int>(column.tabs.unitStart(static_cast<size_t>(start - 1))) : -1;
        boundary.lowerRow = start;
      } else {
        const size_t end = column.tabs.unitEnd(static_cast<size_t>(row));
        boundary.upperRow = start;
        boundary.lowerRow = end < column.views.size() ? static_cast<int>(end) : -1;
      }
      boundary.upperWeight = boundary.upperRow >= 0 ? layout.heightWeight(columnIndex, boundary.upperRow)
                                                    : layout.topGapWeight(columnIndex);
      boundary.lowerWeight = boundary.lowerRow >= 0 ? layout.heightWeight(columnIndex, boundary.lowerRow)
                                                    : layout.bottomGapWeight(columnIndex);
      return boundary;
    }

  } // namespace

  std::unique_ptr<ResizeGrab>
  beginScrollingResize(ScrollingLayout& layout, const View* view, uint32_t edges, const wlr_box& usable) {
    const int column = layout.columnOf(view);
    if (column < 0) {
      return nullptr;
    }
    const bool clearedFullWidth = layout.isFullWidth(column);
    if (clearedFullWidth) {
      layout.clearFullWidthState(column);
    }
    const bool vertical = layout.layoutConfig()->scrolling.direction == ScrollingDirection::Vertical;
    const StripEdges axes = stripEdges(vertical);
    const wlr_box content = layout.contentArea(usable);
    const StripGeometry strip(layout.columns(), layout, vertical ? content.height : content.width);
    ScrollingResizeGrab::Start start{
        .column = column,
        .edges = edges,
        .vertical = vertical,
        .clearedFullWidth = clearedFullWidth,
        .scroll = layout.scroll(),
        .centeredRest = layout.centeredRest(),
        .columnX = strip.x(column),
        // The column's own extent, not the window's: a tab group's bar can take part of it.
        .primaryPx = strip.width(column),
        .stripPrimaryPx = strip.total(),
        .boundary = {},
    };
    if ((edges & (axes.crossStart | axes.crossEnd)) != 0) {
      start.boundary = grabbedBoundary(layout, column, layout.rowOf(view), (edges & axes.crossStart) != 0);
    }
    return std::make_unique<ScrollingResizeGrab>(layout, start);
  }

} // namespace umbriel
