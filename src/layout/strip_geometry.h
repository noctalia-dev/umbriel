#pragma once

#include "layout/layout.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace umbriel {

  // The edges of a tile along and across the strip.
  struct StripEdges {
    uint32_t primaryStart = 0;
    uint32_t primaryEnd = 0;
    uint32_t crossStart = 0;
    uint32_t crossEnd = 0;
  };
  StripEdges stripEdges(bool vertical);

  // Where a strip narrower than the viewport rests along its axis.
  enum class AxisAlign : uint8_t {
    Start,
    Center,
    End,
  };
  AxisAlign resolveAxisAlign(UnderfullStripAlign align, bool vertical);

  // The primary extents the clients of a column accept; no maximum when it is 0.
  struct PrimaryLimits {
    int minimum = 1;
    int maximum = 0;
  };
  PrimaryLimits primaryLimits(const Column& column, const Layout& layout, bool vertical);

  // The constraints of the shown view that makes `column` cover the viewport, fullscreen before edge-maximized. A
  // hidden tab does not count: its group keeps its own width while another tab shows.
  std::optional<LayoutConstraints> viewportCover(const Column& column, const Layout& layout);
  // Whether the column is maximized or covers the viewport.
  bool columnFullWidth(const Column& column, const Layout& layout);

  // Where each column of a scrolling strip lies along the primary axis for a viewport of a given extent, before the
  // scroll offset. A view over the layout's columns for the length of one operation.
  class StripGeometry {
  public:
    // How far a column reaches past the tiled area on each side, reserved so adjacent columns keep their gap.
    struct Bleed {
      int before = 0;
      int after = 0;
    };

    StripGeometry(std::span<const Column> columns, const Layout& layout, int viewport)
        : m_columns(columns), m_layout(layout), m_viewport(viewport) {}

    int viewport() const { return m_viewport; }
    int count() const { return static_cast<int>(m_columns.size()); }
    bool contains(int index) const { return index >= 0 && index < count(); }
    const Column& column(int index) const { return m_columns[static_cast<size_t>(index)]; }
    int holding(const View* view) const { return columnHolding(m_columns, view); }
    const ResolvedLayoutConfig& config() const { return *m_layout.layoutConfig(); }

    int width(int index) const;
    // The leading edge of the column; one past the last column gives the strip's end plus a gap.
    int x(int index) const;
    double center(int index) const;
    int total() const;
    int maxScroll() const;
    // Offset of the first column: the share of the space an underfull strip leaves before it.
    int alignOffset() const;
    Bleed bleed(int index) const;

    bool covers(int index) const { return viewportCover(column(index), m_layout).has_value(); }
    // Whether a full-width column `width` wide fills the viewport. A client can cap a maximized column, and a wide
    // column can span the viewport without being maximized.
    bool fills(int index, int width) const;
    // Whether a column is read through panning: wider than the viewport, but not the fullscreen/maximize overhang
    // (which keeps its single covering offset).
    bool pans(int index) const;

    // Scroll offset putting the column in the middle of the viewport.
    double centeredScroll(int index) const;
    // Scroll offsets where a strip gesture can rest on the column: flush with the viewport's leading and trailing
    // edges, within [0, maxScroll]. A column at least as wide as the viewport (fullscreen, maximize-to-edges) overhangs
    // it by an edge pad on each side, so both are the offset covering the viewport, as a reveal places it.
    std::array<double, 2> snapScrolls(int index) const;
    // Scroll putting `index` and `neighbor` side by side at the edge `neighbor` sits on, for a pair known to fit.
    double pairScroll(int index, int neighbor) const;
    // Whether two columns, with everything between them, need more than one viewport.
    bool pairOverflows(int index, int neighbor) const;

  private:
    std::span<const Column> m_columns;
    const Layout& m_layout;
    int m_viewport;
  };

} // namespace umbriel
