#include "workspace/named_columns.h"

#include "core/log.h"
#include "layout/scrolling.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <iterator>
#include <memory>
#include <string>

namespace umbriel {

  namespace {
    constexpr Logger kLog("workspace");

    struct Placement {
      size_t column = 0;
      int row = 0;
    };

    std::optional<Placement>
    placementOf(const ScrollingLayout& layout, const View* joining, std::string_view name, std::optional<int> order) {
      if (name.empty()) {
        return std::nullopt;
      }
      const auto& columns = layout.columns();
      for (size_t columnIndex = 0; columnIndex < columns.size(); ++columnIndex) {
        const Column& column = columns[columnIndex];
        const auto anchor = std::ranges::find_if(column.views, [&](const View* existing) {
          return existing != joining
              && existing->openingRules().columnName()
              && *existing->openingRules().columnName() == name;
        });
        if (anchor == column.views.end()) {
          continue;
        }

        const auto before = order
            ? std::ranges::find_if(
                  column.views,
                  [&](const View* existing) {
                    const std::optional<int> existingOrder = existing->openingRules().columnOrder();
                    return existing != joining
                        && existing->openingRules().columnName()
                        && *existing->openingRules().columnName() == name
                        && (!existingOrder || *existingOrder > *order);
                  }
              )
            : column.views.end();
        return Placement{
            .column = columnIndex,
            .row = static_cast<int>(std::distance(column.views.begin(), before)),
        };
      }
      return std::nullopt;
    }

    // Ordered members join the tab group at their insertion row, including either boundary.
    void joinColumn(ScrollingLayout& layout, View* view, const Placement& placement) {
      const auto column = static_cast<int>(placement.column);
      const Column& lane = layout.columns()[placement.column];
      const auto row = static_cast<size_t>(placement.row);
      const TabGroup* group = lane.tabs.groupAt(row);
      if (group == nullptr && row > 0) {
        group = lane.tabs.groupAt(row - 1);
      }
      const View* member = group != nullptr ? lane.views[group->active] : nullptr;
      if (member == nullptr || !layout.insertTab(view, column, placement.row, member)) {
        layout.insertViewIntoColumn(view, column, placement.row);
      }
    }
  } // namespace

  std::optional<size_t>
  NamedColumns::columnFor(const View* joining, std::string_view name, std::optional<int> order) const {
    const ScrollingLayout* scrolling = m_workspace.scrollingLayout();
    const std::optional<Placement> placement =
        scrolling != nullptr ? placementOf(*scrolling, joining, name, order) : std::nullopt;
    return placement ? std::optional{placement->column} : std::nullopt;
  }

  bool NamedColumns::join(View* view) {
    ScrollingLayout* scrolling = m_workspace.scrollingLayout();
    const std::optional<std::string>& name = view->openingRules().columnName();
    const std::optional<Placement> placement = scrolling != nullptr && name
        ? placementOf(*scrolling, view, *name, view->openingRules().columnOrder())
        : std::nullopt;
    setOwnsExtent(view, scrolling != nullptr && name.has_value() && !placement);
    if (placement) {
      joinColumn(*scrolling, view, *placement);
    }
    return placement.has_value();
  }

  void NamedColumns::applyRule(View* view, const Extent& initial, Change change) {
    ScrollingLayout* scrolling = m_workspace.scrollingLayout();
    if (view == nullptr
        || !view->mapped()
        || !view->placement().tiled()
        || scrolling == nullptr
        || !view->openingRules().columnName()) {
      return;
    }
    const std::string& name = *view->openingRules().columnName();
    const auto restoreMaximizedColumn = [&] {
      const int column = scrolling->columnOf(view);
      if (column >= 0
          && view->role().scheduledMaximized()
          && !view->maximize().toEdges()
          && !scrolling->isFullWidth(column)) {
        scrolling->toggleFullWidth(column);
      }
    };
    std::optional<Placement> placement = placementOf(*scrolling, view, name, view->openingRules().columnOrder());
    switch (change) {
    case Change::Name:
      setOwnsExtent(view, !placement);
      break;
    case Change::Order:
      if (placement && static_cast<int>(placement->column) != scrolling->columnOf(view)) {
        return;
      }
      break;
    }
    if (!placement) {
      if (change == Change::Order) {
        return;
      }
      const int previousColumn = scrolling->columnOf(view);
      if (previousColumn < 0 || scrolling->columns()[static_cast<size_t>(previousColumn)].views.size() == 1) {
        return;
      }

      // A late identity change can move a member from an established group to
      // a new one. Start that group in its own adjacent column.
      m_workspace.detachFromLayout(view);
      scrolling->insertView(view, previousColumn + 1);
      if (initial.px) {
        scrolling->setWidthFromPixels(scrolling->columnOf(view), m_workspace.scrollViewportExtent(), *initial.px);
      } else if (initial.fraction) {
        scrolling->setWidthFraction(scrolling->columnOf(view), *initial.fraction);
      }
      restoreMaximizedColumn();
      m_workspace.clampScrollToRange();
      m_workspace.ensureFocusedVisible();
      m_workspace.markArrange(true);
      return;
    }

    const int previousColumn = scrolling->columnOf(view);
    m_workspace.detachFromLayout(view);
    placement = placementOf(*scrolling, view, name, view->openingRules().columnOrder());
    if (!placement) {
      // The earlier lookup found another member. Preserve a valid layout if a
      // future detach path ever removes more than the joining view.
      scrolling->insertView(view, std::clamp(previousColumn, 0, static_cast<int>(scrolling->columns().size())));
      kLog.error("named scrolling column '{}' disappeared while moving a view", name);
    } else {
      joinColumn(*scrolling, view, *placement);
    }
    restoreMaximizedColumn();
    m_workspace.clampScrollToRange();
    m_workspace.ensureFocusedVisible();
    m_workspace.markArrange(true);
  }

  std::optional<Layout::InitialSize> NamedColumns::initialSize(
      View* view, const wlr_box& usable, std::string_view name, std::optional<int> order, bool maximized
  ) const {
    const ScrollingLayout* scrolling = m_workspace.scrollingLayout();
    if (view == nullptr || scrolling == nullptr) {
      return std::nullopt;
    }
    const std::optional<Placement> placement = placementOf(*scrolling, view, name, order);
    if (!placement) {
      return std::nullopt;
    }

    std::unique_ptr<Layout> basePreview = m_workspace.previewLayout();
    auto* preview = dynamic_cast<ScrollingLayout*>(basePreview.get());
    if (preview == nullptr) {
      return std::nullopt;
    }
    if (placement->column >= preview->columns().size()) {
      return std::nullopt;
    }
    const int column = static_cast<int>(placement->column);
    joinColumn(*preview, view, *placement);
    if (maximized && !preview->isFullWidth(column)) {
      preview->toggleFullWidth(column);
    }
    preview->arrange(usable);
    const wlr_box target = preview->targetBox(view);
    return Layout::InitialSize{.width = target.width, .height = target.height};
  }

  bool NamedColumns::setsExtent(const View* view) const {
    return !view->openingRules().columnName() || ownsExtent(view);
  }

  bool NamedColumns::ownsExtent(const View* view) const { return std::ranges::contains(m_extentOwners, view); }

  void NamedColumns::setOwnsExtent(View* view, bool owns) {
    forget(view);
    if (owns) {
      m_extentOwners.push_back(view);
    }
  }

} // namespace umbriel
