#pragma once

#include "layout/layout.h"

#include <optional>
#include <span>
#include <vector>

namespace umbriel {

  class StripGeometry;
  class StripScroll;

  // The columns and the scroll position of a scrolling layout. The lanes' places in the viewport are saved when `strip`
  // has one.
  LayoutCapture captureStrip(const StripGeometry& strip, const StripScroll& scroll);

  // Replays a captured strip in two steps. Rebuilding the columns records a surviving lane anchor; once focus has
  // settled, the viewport returns to it on whatever output the strip then has.
  class StripRestore {
  public:
    void reset() { *this = {}; }
    // The columns of the members that came back. Nothing when `base` is not a scrolling snapshot or the members do not
    // match it.
    std::optional<std::vector<Column>>
    rebuildColumns(const LayoutSnapshot& base, std::span<const LayoutMember> members, StripScroll& scroll);
    // Does nothing unless `base` is the snapshot the columns were rebuilt from. Exact raw offsets are used only when
    // geometry is known to be unchanged.
    void restoreViewport(
        const LayoutSnapshot& base, const StripGeometry& strip, StripScroll& scroll, bool geometryUnchanged
    );

  private:
    // Compared by identity only.
    const LayoutSnapshot* m_snapshot = nullptr;
    View* m_anchor = nullptr;
    double m_centerFraction = 0.5;
    bool m_complete = false;
  };

} // namespace umbriel
