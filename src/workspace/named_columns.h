#pragma once

#include "layout/layout.h"

#include <cstdint>
#include <optional>
#include <string_view>

struct wlr_box;

namespace umbriel {

  class ColumnExtents;
  class View;
  class Workspace;

  // The scrolling columns window rules name: which column a window joins by name, and at which row.
  class NamedColumns {
  public:
    enum class Change : uint8_t { Name, Order };

    NamedColumns(Workspace& workspace, ColumnExtents& extents) : m_workspace(workspace), m_extents(extents) {}

    NamedColumns(const NamedColumns&) = delete;
    NamedColumns& operator=(const NamedColumns&) = delete;

    // The column a window named `name` would join, if a member is already here.
    std::optional<size_t> columnFor(const View* joining, std::string_view name, std::optional<int> order) const;
    // Puts `view` into its named column and records whether it brings the column's extent. False when it names none
    // that is here, which leaves it out of the layout.
    bool join(View* view);
    // Reposition a tiled view after a late title selects its named scrolling-column rule.
    // The initial extent, pixels over a fraction, seeds a new column when its name has no existing member.
    // A name change permits a split; an order-only change preserves manual placement.
    void applyRule(View* view, std::optional<int> initialPx, std::optional<double> initialFraction, Change change);
    // Predict the first configure for a view joining an existing named scrolling column.
    std::optional<Layout::InitialSize> initialSize(
        View* view, const wlr_box& usable, std::string_view name, std::optional<int> order, bool maximized
    ) const;

  private:
    Workspace& m_workspace;
    ColumnExtents& m_extents;
  };

} // namespace umbriel
