#include "workspace/focus_memory.h"

#include "focus/focus_manager.h"
#include "layout/layout.h"
#include "scene/node.h"
#include "view/registry.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <iterator>
#include <utility>
#include <vector>

namespace umbriel {

  namespace {
    bool hasMinimizeFadeAbove(const View& view) {
      if (!view.placement().floating()) {
        return false;
      }
      const auto& frame = view.sceneTree()->node;
      wlr_scene_node* sibling = nullptr;
      wl_list_for_each_reverse(sibling, &frame.parent->children, link) {
        if (sibling == &frame) {
          break;
        }
        const SceneNode* tag = sceneNodeFrom(sibling->data);
        if (sibling->enabled && tag != nullptr && tag->kind == SceneNodeKind::View) {
          const auto* above = static_cast<const View*>(tag);
          if (above->minimize().minimized() && above->fade().minimizeFading()) {
            return true;
          }
        }
      }
      return false;
    }
  } // namespace

  View* FocusMemory::successorOf(const View* view) const {
    if (view == nullptr) {
      return nullptr;
    }

    const int columnIndex = m_workspace.layout().columnOf(view);
    const int rowIndex = m_workspace.layout().rowOf(view);
    const auto& columns = m_workspace.layout().columns();
    const auto mappedCandidate = [view](View* candidate) {
      return candidate != nullptr
          && candidate != view
          && candidate->mapped()
          && !candidate->minimize().minimized()
          && candidate->attachment().inputDelegate()->role().acceptsKeyboardFocus();
    };
    // A hidden tab stands for the tab its group shows.
    const auto shownTab = [this, &columns](View* candidate) {
      const int column = m_workspace.layout().columnOf(candidate);
      return column >= 0
          ? unitEntry(columns[static_cast<size_t>(column)], static_cast<size_t>(m_workspace.layout().rowOf(candidate)))
          : candidate;
    };

    if (View* parent = view->attachment().shellParent();
        mappedCandidate(parent) && parent->workspace() == &m_workspace) {
      return parent;
    }

    // Floating views have no layout successor: hand focus back to the most recently focused mapped view on this
    // workspace, since nothing else refocuses until a destroy-time fallback that unmap-only clients never reach.
    if (columnIndex < 0 || columnIndex >= static_cast<int>(columns.size())) {
      for (const auto& entry : m_views.placementRoots()) {
        if (View* candidate = shownTab(entry.get());
            mappedCandidate(candidate) && candidate->workspace() == &m_workspace) {
          return candidate;
        }
      }
      return nullptr;
    }

    const Column& lane = columns[static_cast<size_t>(columnIndex)];
    const auto at = static_cast<size_t>(rowIndex);
    // A tab leaving its group hands focus to the tab the group shows next: the one before it, or after it when it was
    // the first.
    if (const TabGroup* group = lane.tabs.groupAt(at); group != nullptr && group->count > 1) {
      const size_t next = group->active != at ? group->active : at > group->first ? at - 1 : at + 1;
      if (mappedCandidate(lane.views[next])) {
        return lane.views[next];
      }
    }
    for (int row = rowIndex - 1; row >= 0; --row) {
      if (View* candidate = unitEntry(lane, static_cast<size_t>(row)); mappedCandidate(candidate)) {
        return candidate;
      }
    }
    for (int row = rowIndex + 1; row < static_cast<int>(lane.views.size()); ++row) {
      if (View* candidate = unitEntry(lane, static_cast<size_t>(row)); mappedCandidate(candidate)) {
        return candidate;
      }
    }
    const auto recentInColumn = [&](int targetColumn) -> View* {
      const auto& members = columns[static_cast<size_t>(targetColumn)].views;
      for (const auto& entry : m_views.placementRoots()) {
        View* candidate = shownTab(entry.get());
        if (mappedCandidate(candidate) && std::ranges::find(members, candidate) != members.end()) {
          return candidate;
        }
      }
      return nullptr;
    };
    // Keep geometric column proximity, but preserve focus memory within that column. Row order is placement, not
    // history: closing a temporary neighboring column should return to the row the user was working in.
    for (int targetColumn = columnIndex - 1; targetColumn >= 0; --targetColumn) {
      if (View* candidate = recentInColumn(targetColumn)) {
        return candidate;
      }
    }
    for (int targetColumn = columnIndex + 1; targetColumn < static_cast<int>(columns.size()); ++targetColumn) {
      if (View* candidate = recentInColumn(targetColumn)) {
        return candidate;
      }
    }

    const auto current = std::ranges::find(m_workspace.allViews(), view);
    if (current != m_workspace.allViews().end()) {
      for (auto candidate = std::make_reverse_iterator(current); candidate != m_workspace.allViews().rend();
           ++candidate) {
        if (mappedCandidate(*candidate)) {
          return *candidate;
        }
      }
      for (auto candidate = std::next(current); candidate != m_workspace.allViews().end(); ++candidate) {
        if (mappedCandidate(*candidate)) {
          return *candidate;
        }
      }
    }
    return nullptr;
  }

  void FocusMemory::handOver(View& successor) {
    const bool deferRaise = hasMinimizeFadeAbove(successor);
    m_focus.focusView(&successor, deferRaise ? FocusReason::MinimizeHandoff : FocusReason::Directional);
    m_raisePending = deferRaise && m_workspace.focusedView() == &successor;
  }

  void FocusMemory::finishHandOver() {
    View* focused = m_workspace.focusedView();
    if (!m_raisePending || focused == nullptr || hasMinimizeFadeAbove(*focused)) {
      return;
    }
    m_raisePending = false;
    if (m_workspace.active()) {
      m_workspace.setFocusedView(focused);
    }
  }

  void FocusMemory::focusing(const View* view, bool raise) {
    if (raise || view != m_workspace.focusedView()) {
      m_raisePending = false;
    }
  }

  void FocusMemory::toggleShowDesktop() {
    View* focus = m_workspace.focusedView();
    // The focused window goes last, so focus is handed on once instead of through every other window.
    std::vector<View*> views = m_workspace.allViews();
    if (const auto focused = std::ranges::find(views, focus); focused != views.end()) {
      std::rotate(focused, std::next(focused), views.end());
    }
    bool hid = false;
    for (View* view : views) {
      hid = (!view->minimize().minimized() && view->minimize().request()) || hid;
    }
    if (hid) {
      m_shownDesktopFocus = focus;
      return;
    }
    // Nothing left to hide: bring back every minimized window here, however it was minimized.
    View* latest = nullptr;
    for (View* view : m_workspace.allViews()) {
      if (!view->mapped() || !view->minimize().minimized()) {
        continue;
      }
      if (latest == nullptr || view->minimize().serial() > latest->minimize().serial()) {
        latest = view;
      }
      view->minimize().set(false);
    }
    focus = std::exchange(m_shownDesktopFocus, nullptr);
    if (focus == nullptr || !focus->mapped() || focus->minimize().minimized() || focus->workspace() != &m_workspace) {
      focus = m_workspace.focusedView() != nullptr ? nullptr : latest;
    }
    if (focus != nullptr) {
      m_focus.focusView(focus, FocusReason::Directional);
    }
  }

  void FocusMemory::forget(const View* view) {
    if (m_shownDesktopFocus == view) {
      m_shownDesktopFocus = nullptr;
    }
  }

} // namespace umbriel
