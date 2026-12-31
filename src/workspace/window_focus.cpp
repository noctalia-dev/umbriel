#include "workspace/window_focus.h"

#include "layout/layout.h"
#include "overview/overview.h"
#include "view/pointer_hold.h"
#include "view/registry.h"
#include "view/view.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <string_view>
#include <tuple>
#include <vector>

namespace umbriel {

  bool isHorizontal(wlr_direction direction) {
    return direction == WLR_DIRECTION_LEFT || direction == WLR_DIRECTION_RIGHT;
  }

  int stepOf(wlr_direction direction) {
    return direction == WLR_DIRECTION_LEFT || direction == WLR_DIRECTION_UP ? -1 : 1;
  }

  wlr_direction directionOf(bool horizontal, int step) {
    return horizontal ? (step < 0 ? WLR_DIRECTION_LEFT : WLR_DIRECTION_RIGHT)
                      : (step < 0 ? WLR_DIRECTION_UP : WLR_DIRECTION_DOWN);
  }

  View* windowAlongStrip(Workspace& workspace, int step) {
    View* focused = workspace.focusedView();
    workspace.flushArrange();
    if (const auto horizontal = workspace.layout().focusHorizontalLeaf(focused, step)) {
      return *horizontal;
    }
    const int current = workspace.layout().columnOf(focused);
    const int target = current + step;
    if (current < 0 || target < 0 || target >= static_cast<int>(workspace.layout().columns().size())) {
      return nullptr;
    }
    return columnEntry(workspace.layout().columns()[static_cast<size_t>(target)]);
  }

  namespace {

    View* withinLane(Workspace& workspace, int step) {
      View* focused = workspace.focusedView();
      workspace.flushArrange();
      if (const auto vertical = workspace.layout().focusVerticalLeaf(focused, step)) {
        return *vertical;
      }
      const int column = workspace.layout().columnOf(focused);
      const int row = workspace.layout().rowOf(focused);
      if (column < 0 || row < 0) {
        return nullptr;
      }
      // A tab group is one unit of its column: focus steps past its hidden tabs and enters it at the tab it shows.
      const Column& lane = workspace.layout().columns()[static_cast<size_t>(column)];
      const auto at = static_cast<size_t>(row);
      if (step > 0) {
        return unitEntry(lane, lane.tabs.unitEnd(at));
      }
      const size_t start = lane.tabs.unitStart(at);
      return step < 0 && start > 0 ? unitEntry(lane, start - 1) : nullptr;
    }

    // Directional focus lands on the most recently focused window of the group the move entered (target column, or
    // crossed dwindle subtree). Moves that stay inside one group keep `target`.
    View* recentPeer(const Workspace& workspace, View* target, const ViewRegistry& recent) {
      View* focused = workspace.focusedView();
      if (target == nullptr || workspace.group() == nullptr) {
        return target;
      }
      const std::vector<View*> peers = workspace.layout().focusPeers(focused, target);
      // A single peer is the only window the move may land on, such as the tab a tabbed column shows.
      if (peers.size() == 1) {
        return peers.front();
      }
      if (peers.empty()) {
        return target;
      }
      for (const auto& entry : recent.placementRoots()) {
        View* candidate = entry.get();
        if (candidate->mapped()
            && candidate->workspace() == &workspace
            && std::ranges::find(peers, candidate) != peers.end()) {
          return candidate;
        }
      }
      return target;
    }

    View* floatingNeighbor(Workspace& workspace, bool horizontal, int direction, const Overview& overview) {
      View* focused = workspace.focusedView();
      workspace.flushArrange();
      const bool hidesPinned = overview.interactive() && !overview.spread();
      const auto target = [](View* view) {
        const wlr_box box = view->placement().targetBox();
        return LayoutTarget{.view = view, .x = box.x, .y = box.y, .width = box.width, .height = box.height};
      };
      std::vector<LayoutTarget> candidates;
      candidates.reserve(workspace.allViews().size());
      for (View* view : workspace.allViews()) {
        if (view == focused
            || !view->placement().floating()
            || !view->mapped()
            || view->minimize().minimized()
            || (hidesPinned && view->placement().pinned())
            || view->attachment().attached()
            || view->tabHidden()
            || !view->attachment().inputDelegate()->role().acceptsKeyboardFocus()) {
          continue;
        }
        candidates.push_back(target(view));
      }
      return spatialFocusNeighbor(target(focused), candidates, horizontal, direction);
    }

  } // namespace

  View* windowTowards(Workspace& workspace, wlr_direction direction, const WindowSearch& search) {
    const bool horizontal = isHorizontal(direction);
    const int step = stepOf(direction);
    if (const View* focused = workspace.focusedView(); focused != nullptr && focused->placement().floating()) {
      return floatingNeighbor(workspace, horizontal, step, search.overview);
    }
    if (workspace.layoutMode() == LayoutMode::Stacking) {
      return windowInCycle(workspace, step, search.hold);
    }
    View* target =
        horizontal == workspace.scrollingVertical() ? withinLane(workspace, step) : windowAlongStrip(workspace, step);
    return recentPeer(workspace, target, search.recent);
  }

  View* windowInCycle(const Workspace& workspace, int step, const PointerHold& hold) {
    const bool stacking = workspace.layoutMode() == LayoutMode::Stacking;
    std::vector<View*> ring;
    // A tab group is one stop, at the tab it shows.
    for (const Column& column : workspace.layout().columns()) {
      for (size_t row = 0; row < column.views.size(); row = column.tabs.unitEnd(row)) {
        ring.push_back(unitEntry(column, row));
      }
    }
    const auto& floatingOrder = stacking ? workspace.allViews() : workspace.floating().order();
    std::ranges::copy_if(floatingOrder, std::back_inserter(ring), [](const View* view) {
      return view->mapped() && view->placement().floating() && !view->minimize().minimized();
    });
    if (stacking) {
      // Match the position and identity order exposed to foreign-toplevel clients, including live floating drags.
      std::ranges::stable_sort(ring, {}, [&hold](const View* view) {
        const bool dragging = hold.moves(view) || hold.toplevelDrag() == view;
        const char* id = view->foreign().identifier();
        return std::tuple{
            dragging ? view->motion().layoutX() : view->motion().targetX(),
            dragging ? view->motion().layoutY() : view->motion().targetY(),
            std::string_view(id != nullptr ? id : ""),
        };
      });
    }
    if (ring.size() < 2) {
      return nullptr;
    }

    const auto focused = std::ranges::find(ring, workspace.focusedView());
    if (focused == ring.end()) {
      return step > 0 ? ring.front() : ring.back();
    }
    const auto index = static_cast<std::ptrdiff_t>(focused - ring.begin());
    const auto count = static_cast<std::ptrdiff_t>(ring.size());
    const auto target = (index + step % count + count) % count;
    return ring[static_cast<size_t>(target)];
  }

  View* firstColumnWindow(const Workspace& workspace) {
    const auto& columns = workspace.layout().columns();
    if (columns.empty()) {
      return nullptr;
    }
    return columnEntry(columns.front());
  }

  View* lastColumnWindow(const Workspace& workspace) {
    const auto& columns = workspace.layout().columns();
    if (columns.empty()) {
      return nullptr;
    }
    return columnEntry(columns.back());
  }

  View* recentWindowAcrossLayers(const Workspace& workspace, const View* from, const ViewRegistry& recent) {
    const bool seekFloating = from == nullptr || !from->placement().floating();
    for (const auto& entry : recent.placementRoots()) {
      View* view = entry.get();
      if (view != from
          && view->mapped()
          && !view->minimize().minimized()
          && view->workspace() == &workspace
          && view->placement().floating() == seekFloating) {
        return view;
      }
    }
    return nullptr;
  }

  View* recentWindowExcept(const View* current, const ViewRegistry& recent) {
    for (const auto& entry : recent.placementRoots()) {
      View* view = entry.get();
      if (view != current && view->mapped() && !view->minimize().minimized() && view->workspace() != nullptr) {
        return view;
      }
    }
    return nullptr;
  }

  View* lastMinimizedWindow(const Workspace& workspace) {
    View* latest = nullptr;
    for (View* view : workspace.allViews()) {
      if (view->mapped()
          && view->minimize().minimized()
          && (latest == nullptr || view->minimize().serial() > latest->minimize().serial())) {
        latest = view;
      }
    }
    return latest;
  }

} // namespace umbriel
