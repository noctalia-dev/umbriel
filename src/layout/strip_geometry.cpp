#include "layout/strip_geometry.h"

#include "config/layout.h"
#include "layout/column_stack.h"

#include <algorithm>
#include <cmath>

// wlr_box and WLR_EDGE_* only. Layout geometry must not pull src/wlr.h, which
// drags SceneFX and the renderer into a translation unit that does arithmetic.
extern "C" {
#include <wlr/util/box.h>
#include <wlr/util/edges.h>
}

namespace umbriel {

  StripEdges stripEdges(bool vertical) {
    if (vertical) {
      return {
          .primaryStart = WLR_EDGE_TOP,
          .primaryEnd = WLR_EDGE_BOTTOM,
          .crossStart = WLR_EDGE_LEFT,
          .crossEnd = WLR_EDGE_RIGHT,
      };
    }
    return {
        .primaryStart = WLR_EDGE_LEFT,
        .primaryEnd = WLR_EDGE_RIGHT,
        .crossStart = WLR_EDGE_TOP,
        .crossEnd = WLR_EDGE_BOTTOM,
    };
  }

  AxisAlign resolveAxisAlign(UnderfullStripAlign align, bool vertical) {
    switch (align) {
    case UnderfullStripAlign::Start:
      return AxisAlign::Start;
    case UnderfullStripAlign::Left:
      return vertical ? AxisAlign::Center : AxisAlign::Start;
    case UnderfullStripAlign::Right:
      return vertical ? AxisAlign::Center : AxisAlign::End;
    case UnderfullStripAlign::Top:
      return vertical ? AxisAlign::Start : AxisAlign::Center;
    case UnderfullStripAlign::Bottom:
      return vertical ? AxisAlign::End : AxisAlign::Center;
    case UnderfullStripAlign::Center:
      return AxisAlign::Center;
    }
    return AxisAlign::Center;
  }

  PrimaryLimits primaryLimits(const Column& column, const Layout& layout, bool vertical) {
    PrimaryLimits limits;
    for (const View* view : column.views) {
      if (view == nullptr) {
        continue;
      }
      const LayoutConstraints constraints = layout.constraintsFor(view);
      limits.minimum = std::max(limits.minimum, vertical ? constraints.minHeight : constraints.minWidth);
      const int maximum = vertical ? constraints.maxHeight : constraints.maxWidth;
      if (maximum > 0) {
        limits.maximum = limits.maximum > 0 ? std::min(limits.maximum, maximum) : maximum;
      }
    }
    return limits;
  }

  std::optional<LayoutConstraints> viewportCover(const Column& column, const Layout& layout) {
    std::optional<LayoutConstraints> cover;
    for (size_t row = 0; row < column.views.size(); ++row) {
      const View* view = column.views[row];
      if (view == nullptr || column.tabs.hidden(row)) {
        continue;
      }
      const LayoutConstraints constraints = layout.constraintsFor(view);
      if (constraints.fullscreen) {
        return constraints;
      }
      if (constraints.maximizedToEdges) {
        cover = constraints;
      }
    }
    return cover;
  }

  bool columnFullWidth(const Column& column, const Layout& layout) {
    return column.savedWidthFrac > 0.0 || viewportCover(column, layout);
  }

  int StripGeometry::width(int index) const {
    if (!contains(index)) {
      return 0;
    }
    const Column& target = column(index);
    // Fullscreen lanes fill the entire viewport, bypassing widthFrac and size-hint clamps.
    if (covers(index)) {
      return std::max(1, m_viewport + 2 * config().edgePad);
    }
    const int gap = config().totalGap;
    const auto slotExtent = static_cast<double>(m_viewport + gap);
    double slotStart = 0.0;
    for (const Column& earlier : m_columns.first(static_cast<size_t>(index))) {
      // A full-width column keeps its normal slot, so toggling it does not re-round the columns after it.
      slotStart += column_stack::normalExtent(earlier) * slotExtent;
    }
    const double slotEnd = slotStart + target.widthFrac * slotExtent;
    int width = static_cast<int>(std::lround(slotEnd) - std::lround(slotStart)) - gap;
    // A client minimum widens a column up to one viewport, or to the column's own wider extent: only user-set extents
    // span several viewports, so a client never creates a wide column.
    const PrimaryLimits limits =
        primaryLimits(target, m_layout, config().scrolling.direction == ScrollingDirection::Vertical);
    width = std::max(width, std::min(limits.minimum, std::max(width, m_viewport)));
    if (limits.maximum > 0) {
      width = std::min(width, limits.maximum);
    }
    // No viewport ceiling: a column may span several viewports (kMaxWideFraction bounds it at set time), so the strip
    // is longer than the output and scrolls.
    return std::clamp(width, 1, m_layout.fractionalWidth(m_viewport, kMaxWideFraction));
  }

  int StripGeometry::x(int index) const {
    const int end = std::clamp(index, 0, count());
    int x = alignOffset();
    for (int i = 0; i < end; ++i) {
      const Bleed reach = bleed(i);
      x += reach.before + width(i) + config().totalGap + reach.after;
    }
    if (contains(index)) {
      // The column's own leading bleed. Presentation subtracts the same inset,
      // so the window starts one gap after the previous column's border.
      x += bleed(index).before;
    }
    return x;
  }

  double StripGeometry::center(int index) const {
    return static_cast<double>(x(index)) + static_cast<double>(width(index)) / 2.0;
  }

  int StripGeometry::total() const {
    if (m_columns.empty()) {
      return 0;
    }
    const int gap = config().totalGap;
    int total = -gap;
    for (int i = 0; i < count(); ++i) {
      const Bleed reach = bleed(i);
      total += reach.before + width(i) + gap + reach.after;
    }
    return std::max(0, total);
  }

  int StripGeometry::maxScroll() const { return std::max(0, total() - m_viewport); }

  int StripGeometry::alignOffset() const {
    // A strip wider than the viewport starts at 0 and is read through scrolling; only the leftover space of a
    // narrower one is distributed by the alignment.
    const int slack = m_viewport - total();
    if (slack <= 0) {
      return 0;
    }
    const bool vertical = config().scrolling.direction == ScrollingDirection::Vertical;
    switch (resolveAxisAlign(config().scrolling.underfullStrip, vertical)) {
    case AxisAlign::Start:
      return 0;
    case AxisAlign::Center:
      return slack / 2;
    case AxisAlign::End:
      return slack;
    }
    return 0;
  }

  // An edge-maximized view covers the struts; a fullscreen view also covers the layer-shell exclusive zones.
  // The view draws no border, so its border share of the gap is dropped.
  StripGeometry::Bleed StripGeometry::bleed(int index) const {
    const auto cover = viewportCover(column(index), m_layout);
    if (!cover) {
      return {};
    }
    const LayoutStruts& struts = config().struts;
    const LayoutStruts insets = cover->fullscreen ? cover->fullscreenInsets : LayoutStruts{};
    const int border = config().totalGap - config().edgePad;
    return config().scrolling.direction == ScrollingDirection::Vertical
        ? Bleed{.before = struts.top + insets.top - border, .after = struts.bottom + insets.bottom - border}
        : Bleed{.before = struts.left + insets.left - border, .after = struts.right + insets.right - border};
  }

  bool StripGeometry::fills(int index, int width) const {
    return width >= m_viewport && contains(index) && columnFullWidth(column(index), m_layout);
  }

  bool StripGeometry::pans(int index) const { return contains(index) && width(index) > m_viewport && !covers(index); }

  double StripGeometry::centeredScroll(int index) const {
    return std::round(x(index) - static_cast<double>(m_viewport - width(index)) / 2.0);
  }

  std::array<double, 2> StripGeometry::snapScrolls(int index) const {
    const auto max = static_cast<double>(maxScroll());
    if (width(index) >= m_viewport && covers(index)) {
      // Fullscreen and maximize-to-edges overhang by the edge pads: the single offset covering the viewport. Any other
      // column wider than the viewport is pannable and rests at both edges.
      const double cover = std::clamp(centeredScroll(index), 0.0, max);
      return {cover, cover};
    }
    const auto leading = static_cast<double>(x(index));
    return {
        std::clamp(leading, 0.0, max),
        std::clamp(leading + static_cast<double>(width(index) - m_viewport), 0.0, max),
    };
  }

  double StripGeometry::pairScroll(int index, int neighbor) const {
    const int leading = x(neighbor);
    const int edge = neighbor < index ? leading : leading + width(neighbor) - m_viewport;
    return std::clamp(static_cast<double>(edge), 0.0, static_cast<double>(maxScroll()));
  }

  bool StripGeometry::pairOverflows(int index, int neighbor) const {
    // Leading edge of the first column to trailing edge of the second, so the pair's own widths both count.
    const int first = std::min(index, neighbor);
    const int last = std::max(index, neighbor);
    return x(last) - x(first) + width(last) > m_viewport;
  }

} // namespace umbriel
