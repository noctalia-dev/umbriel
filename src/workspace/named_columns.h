#pragma once

#include "layout/layout.h"

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

struct wlr_box;

namespace umbriel {

  class View;
  class Workspace;

  // The scrolling columns window rules name: which column a window joins by name and at which row, and which window's
  // rule set the extent of each.
  class NamedColumns {
  public:
    enum class Change : uint8_t { Name, Order };
    // An extent a rule asks for, pixels over a fraction.
    struct Extent {
      std::optional<int> px;
      std::optional<double> fraction;
    };

    explicit NamedColumns(Workspace& workspace) : m_workspace(workspace) {}

    NamedColumns(const NamedColumns&) = delete;
    NamedColumns& operator=(const NamedColumns&) = delete;

    // The column a window named `name` would join, if a member is already here.
    std::optional<size_t> columnFor(const View* joining, std::string_view name, std::optional<int> order) const;
    // Puts `view` into its named column and records whether it brings the column's extent. False when it names none
    // that is here, which leaves it out of the layout.
    bool join(View* view);
    // Reposition a tiled view after a late title selects its named scrolling-column rule.
    // The initial extent seeds a new column when its name has no existing member.
    // A name change permits a split; an order-only change preserves manual placement.
    void applyRule(View* view, const Extent& initial, Change change);
    // Predict the first configure for a view joining an existing named scrolling column.
    std::optional<Layout::InitialSize> initialSize(
        View* view, const wlr_box& usable, std::string_view name, std::optional<int> order, bool maximized
    ) const;

    // Whether `view` founded its named column here.
    bool ownsExtent(const View* view) const;
    // Whether a rule or saved extent of `view` applies to its column: joining a named one keeps the extent it has.
    bool setsExtent(const View* view) const;
    void setOwnsExtent(View* view, bool owns);
    void forget(const View* view) { std::erase(m_extentOwners, view); }

  private:
    Workspace& m_workspace;
    std::vector<View*> m_extentOwners;
  };

} // namespace umbriel
