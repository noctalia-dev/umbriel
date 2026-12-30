#include "workspace/column_extents.h"

#include "layout/scrolling.h"
#include "view/view.h"
#include "workspace/workspace.h"

#include <algorithm>

namespace umbriel {

  std::optional<double> ColumnExtents::fraction(const View& view) const {
    const ScrollingLayout* scrolling = m_workspace.scrollingLayout();
    const int column = scrolling != nullptr ? scrolling->columnOf(&view) : -1;
    return column >= 0 ? std::optional{scrolling->widthFraction(column)} : std::nullopt;
  }

  double ColumnExtents::defaultFraction() const { return m_workspace.scrollingLayout()->widthFraction(-1); }

  void ColumnExtents::apply(int column, std::optional<int> px, std::optional<double> fraction) {
    ScrollingLayout* scrolling = m_workspace.scrollingLayout();
    if (px) {
      scrolling->setWidthFromPixels(column, m_workspace.scrollViewportExtent(), *px);
    } else if (fraction) {
      scrolling->setWidthFraction(column, *fraction);
    }
  }

  void ColumnExtents::set(View& view, std::optional<int> px, std::optional<double> fraction, bool animate) {
    const ScrollingLayout* scrolling = m_workspace.scrollingLayout();
    if (const int column = scrolling != nullptr ? scrolling->columnOf(&view) : -1; column >= 0) {
      apply(column, px, fraction);
      m_workspace.markArrange(animate);
    }
  }

  bool ColumnExtents::restore(View& view, std::optional<int> px, std::optional<double> fraction) {
    const ScrollingLayout* scrolling = m_workspace.scrollingLayout();
    const int column = scrolling != nullptr ? scrolling->columnOf(&view) : -1;
    if (column >= 0 && speaksFor(&view)) {
      apply(column, px, fraction);
    }
    return column >= 0;
  }

  bool ColumnExtents::owns(const View* view) const { return std::ranges::contains(m_owners, view); }

  void ColumnExtents::setOwns(View* view, bool owns) {
    forget(view);
    if (owns) {
      m_owners.push_back(view);
    }
  }

  bool ColumnExtents::speaksFor(const View* view) const { return !view->openingRules().columnName() || owns(view); }

  void ColumnExtents::saveAll() {
    for (const Column& column : m_workspace.layout().columns()) {
      for (View* view : column.views) {
        view->placement().setSavedScrollingExtent({});
      }
      if (!column.views.empty()) {
        column.views.front()->placement().setSavedScrollingExtent(
            {.px = std::nullopt, .fraction = column.savedWidthFrac > 0 ? column.savedWidthFrac : column.widthFrac}
        );
      }
    }
  }

  void ColumnExtents::restoreAll() {
    const auto& columns = m_workspace.layout().columns();
    for (size_t index = 0; index < columns.size(); ++index) {
      View* view = columns[index].views.front();
      const SavedScrollingExtent saved = view->placement().savedScrollingExtent();
      apply(static_cast<int>(index), saved.px, saved.fraction);
      view->placement().setSavedScrollingExtent({});
    }
  }

} // namespace umbriel
