#pragma once

#include "layout/layout.h"
#include "layout/master_areas.h"

namespace umbriel {

  // Resize session over the master fraction and one row boundary, both owned by the layout.
  class MasterResizeGrab final : public ResizeGrab {
  public:
    // The master area's split: null fraction when the grab moves no vertical boundary.
    struct Split {
      double* fraction = nullptr;
      double start = 0.0;
      double span = 0.0;
      double sign = 0.0;
    };
    // Two neighbouring rows sharing the grabbed boundary; -1 when the grab moves none.
    struct Rows {
      MasterArea* area = nullptr;
      int upper = -1;
      double weightSum = 0.0;
      double upperHeight = 0.0;
      double lowerHeight = 0.0;
    };
    MasterResizeGrab(const Layout* layout, const Split& split, const Rows& rows)
        : m_layout(layout), m_split(split), m_rows(rows) {}

    void applyDelta(double dx, double dy, const wlr_box& usable) override;
    const Layout* ownerLayout() const override { return m_layout; }

  private:
    const Layout* m_layout;
    Split m_split;
    Rows m_rows;
  };

} // namespace umbriel
