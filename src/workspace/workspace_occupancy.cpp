#include "workspace/workspace_occupancy.h"

#include "config/store.h"
#include "layout/layout.h"
#include "view/view.h"
#include "workspace/named_columns.h"
#include "workspace/workspace.h"

#include <algorithm>

namespace umbriel {

  namespace {
    // Whether a window shares its workspace with the others, which is what `match.is_only_window` measures. A pinned
    // window floats above the workspace rather than on it, and a scratchpad window has already left it, so neither
    // counts as company.
    bool sharesWorkspace(const View* view) { return view != nullptr && view->mapped() && !view->placement().pinned(); }

    // The sole non-empty column, or null while the layout holds no column or more than one.
    const Column* onlyTiledColumn(const Layout& layout) {
      const Column* only = nullptr;
      for (const Column& column : layout.columns()) {
        if (column.views.empty()) {
          continue;
        }
        if (only != nullptr) {
          return nullptr;
        }
        only = &column;
      }
      return only;
    }

    // The column whose members are alone together; master and dwindle only match their sole tiled window.
    const Column* aloneColumn(const Layout& layout) {
      const Column* only = onlyTiledColumn(layout);
      if (only == nullptr) {
        return nullptr;
      }
      if (layout.mode() != LayoutMode::Scrolling && only->views.size() > 1) {
        return nullptr;
      }
      return only;
    }
  } // namespace

  bool WorkspaceOccupancy::occupied() const { return std::ranges::any_of(m_workspace.allViews(), sharesWorkspace); }

  bool WorkspaceOccupancy::onlyTile(const View* view) const {
    for (const Column& column : m_workspace.layout().columns()) {
      for (View* member : column.views) {
        if (member != view) {
          return false;
        }
      }
    }
    return true;
  }

  bool WorkspaceOccupancy::aloneInLayout(const View* view) const {
    const Column* only = aloneColumn(m_workspace.layout());
    return only != nullptr && std::ranges::find(only->views, view) != only->views.end();
  }

  bool WorkspaceOccupancy::wouldBeAlone(
      const View* view, std::string_view namedScrollingColumn, std::optional<int> order
  ) const {
    const Column* only = aloneColumn(m_workspace.layout());
    if (only == nullptr) {
      // No column yet: the view starts the only one. More than one column means it cannot become alone.
      return std::ranges::none_of(m_workspace.layout().columns(), [](const Column& column) {
        return !column.views.empty();
      });
    }
    if (std::ranges::find(only->views, view) != only->views.end()) {
      return true;
    }
    const std::optional<size_t> column = m_workspace.namedColumns().columnFor(view, namedScrollingColumn, order);
    return column && *column == static_cast<size_t>(only - m_workspace.layout().columns().data());
  }

  bool WorkspaceOccupancy::onlyWindow(const View* view) const {
    // A window that does not count as company cannot be the only one either.
    if (!sharesWorkspace(view)) {
      return false;
    }
    return std::ranges::all_of(m_workspace.allViews(), [&](const View* other) {
      return other == view || !sharesWorkspace(other);
    });
  }

  // Tells every window whether it is alone, and whether it is the workspace's only window, but only when one of those
  // answers changed. Alone follows the membership of the alone column; the other question compares its count and
  // holder. The config version is part of both answers, so a reload is noticed even when no window moved and a window
  // replaced by another at the same time is still seen as new. The guard stops the window handlers from triggering
  // another pass.
  void WorkspaceOccupancy::refreshRules() {
    if (m_refreshing) {
      return;
    }
    const Column* only = aloneColumn(m_workspace.layout());
    const bool aloneChanged = only != nullptr ? !std::ranges::equal(m_lastAlone, only->views) : !m_lastAlone.empty();
    View* soleVisible = nullptr;
    size_t visibleViewCount = 0;
    for (View* other : m_workspace.allViews()) {
      if (!sharesWorkspace(other)) {
        continue;
      }
      ++visibleViewCount;
      if (visibleViewCount == 1) {
        soleVisible = other;
      }
    }
    if (visibleViewCount != 1) {
      soleVisible = nullptr;
    }
    const uint64_t generation = configStore().generation();
    if (!aloneChanged
        && visibleViewCount == m_lastWindowCount
        && soleVisible == m_lastOnlyWindow
        && generation == m_lastGeneration) {
      return;
    }
    if (only != nullptr) {
      m_lastAlone = only->views;
    } else {
      m_lastAlone.clear();
    }
    m_lastWindowCount = visibleViewCount;
    m_lastOnlyWindow = soleVisible;
    m_lastGeneration = generation;
    m_refreshing = true;
    for (View* view : m_workspace.allViews()) {
      if (view != nullptr && view->mapped()) {
        view->alone().stateChanged();
      }
    }
    m_refreshing = false;
  }

  void WorkspaceOccupancy::forget(const View* view) {
    std::erase(m_lastAlone, view);
    if (view == m_lastOnlyWindow) {
      m_lastOnlyWindow = nullptr;
    }
  }

} // namespace umbriel
