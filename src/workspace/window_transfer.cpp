#include "workspace/window_transfer.h"

#include "focus/focus_manager.h"
#include "layout/layout.h"
#include "layout/scrolling.h"
#include "scene/desktop_output.h"
#include "view/view.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"
#include "workspace/workspace_inventory.h"

#include <cstddef>
#include <vector>

namespace umbriel {

  namespace {

    // The width a scrolling column has or returns to, which a window leaving it takes along.
    struct CarriedWidth {
      double fraction = 0.0;
      bool full = false;
    };

    std::optional<CarriedWidth> carriedWidth(const Workspace* source, const View& view) {
      const ScrollingLayout* layout = source != nullptr ? source->scrollingLayout() : nullptr;
      const int column = layout != nullptr ? layout->columnOf(&view) : -1;
      if (column < 0) {
        return std::nullopt;
      }
      const Column& lane = layout->columns()[static_cast<size_t>(column)];
      return CarriedWidth{
          .fraction = lane.savedWidthFrac > 0.0 ? lane.savedWidthFrac : lane.widthFrac,
          .full = layout->isFullWidth(column),
      };
    }

    void applyCarriedWidth(Workspace& target, const View& view, const CarriedWidth& width) {
      ScrollingLayout* layout = target.scrollingLayout();
      const int column = layout != nullptr ? layout->columnOf(&view) : -1;
      if (column < 0) {
        return;
      }
      layout->setWidthFraction(column, width.fraction);
      if (width.full && !layout->isFullWidth(column)) {
        layout->toggleFullWidth(column);
      }
      target.markArrange(true);
    }

    void rebuildTransferredColumn(Workspace& target, const Column& column, int targetIndex) {
      if (column.views.empty()) {
        return;
      }
      if (target.layoutMode() == LayoutMode::Stacking) {
        for (View* view : column.views) {
          view->moveToWorkspace(&target);
        }
        return;
      }
      View* first = column.views.front();
      first->moveToWorkspace(&target, /*attachToLayout=*/false);
      target.layout().insertView(first, targetIndex);
      View* insertionAnchor = first;
      for (size_t row = 1; row < column.views.size(); ++row) {
        View* view = column.views[row];
        view->moveToWorkspace(&target, /*attachToLayout=*/false);
        target.layout().insertViewIntoColumn(view, target.layout().columnOf(insertionAnchor), static_cast<int>(row));
        if (target.layout().columnOf(view) != target.layout().columnOf(first)) {
          // Splitting layouts flatten a source stack. Advance the insertion
          // anchor so three or more members retain their original order.
          insertionAnchor = view;
        }
      }

      if (ScrollingLayout* scrolling = target.scrollingLayout()) {
        const int targetColumn = scrolling->columnOf(first);
        const double normalWidth = column.savedWidthFrac > 0.0 ? column.savedWidthFrac : column.widthFrac;
        scrolling->setWidthFraction(targetColumn, normalWidth);
        if (column.savedWidthFrac > 0.0) {
          scrolling->toggleFullWidth(targetColumn);
        }
        scrolling->adoptTabs(targetColumn, column.tabs);
        for (size_t row = 0; row < column.heightWeights.size(); row = column.tabs.unitEnd(row)) {
          scrolling->setHeightWeight(targetColumn, static_cast<int>(row), column.heightWeights[row]);
        }
        scrolling->setTopGapWeight(targetColumn, column.topGapWeight);
        scrolling->setBottomGapWeight(targetColumn, column.bottomGapWeight);
      } else if (TabbedContainers* tabs = target.layout().tabbedContainers()) {
        const int targetColumn = target.layout().columnOf(first);
        const auto& targetColumns = target.layout().columns();
        if (targetColumn < 0
            || targetColumn >= static_cast<int>(targetColumns.size())
            || targetColumns[static_cast<size_t>(targetColumn)].views != column.views) {
          // A group merged with existing area rows cannot keep its own display.
          return;
        }
        // A master area can show one group spanning all its rows, not separate
        // groups and standalone rows. Its new-area default cannot change the source display.
        const auto& groups = column.tabs.groups();
        const bool wholeGroup =
            groups.size() == 1 && groups.front().first == 0 && groups.front().count == column.views.size();
        tabs->setTabbed(first, wholeGroup);
        if (wholeGroup) {
          const TabGroup& group = groups.front();
          tabs->selectTab(column.views[group.active]);
          if (group.bar.has_value()) {
            tabs->setTabBar(first, group.bar);
          }
        }
      }
    }

    // Where a column entering `target` goes: beside the focused one, or at the end it came in through.
    int columnInsertIndex(Workspace& target, std::optional<wlr_direction> entering) {
      const int end = static_cast<int>(target.layout().columns().size());
      if (entering && target.scrollingLayout() != nullptr) {
        const bool vertical = target.scrollingVertical();
        if (*entering == (vertical ? WLR_DIRECTION_DOWN : WLR_DIRECTION_RIGHT)) {
          return 0;
        }
        if (*entering == (vertical ? WLR_DIRECTION_UP : WLR_DIRECTION_LEFT)) {
          return end;
        }
      }
      const int focused = target.layout().columnOf(target.focusedView());
      return focused >= 0 ? focused + 1 : end;
    }

    // What one side of a swap brings to the other.
    struct WorkspaceContents {
      // The layout snapshots itself, so a dwindle split tree and a master area ratio survive the transfer the same way
      // scrolling's column widths do.
      LayoutCapture tiles;
      std::vector<View*> floats;
      View* focused = nullptr;
      double scroll = 0.0;
      bool centeredRest = false;
    };

    WorkspaceContents contentsOf(const Workspace& workspace) {
      WorkspaceContents contents;
      contents.tiles = workspace.layout().captureState();
      contents.focused = workspace.focusedView();
      if (const ScrollingLayout* scrolling = workspace.scrollingLayout()) {
        contents.scroll = scrolling->scroll();
        contents.centeredRest = scrolling->centeredRest();
      }
      for (View* view : workspace.allViews()) {
        if (view->placement().floating() && !view->placement().pinned()) {
          contents.floats.push_back(view);
        }
      }
      return contents;
    }

    void sendWindows(const WorkspaceContents& contents, Workspace& target) {
      for (const LayoutMember& member : contents.tiles.members) {
        if (member.view != nullptr) {
          member.view->moveToWorkspace(&target, /*attachToLayout=*/false);
        }
      }
      for (View* view : contents.floats) {
        view->floatingGeometry().rememberPosition();
        view->moveToWorkspace(&target, /*attachToLayout=*/false);
      }
    }

    void placeWindows(const WorkspaceContents& contents, Workspace& target) {
      const LayoutCapture& tiles = contents.tiles;
      if (target.layoutMode() == LayoutMode::Stacking) {
        for (const LayoutMember& member : tiles.members) {
          if (member.view != nullptr) {
            target.layoutAttach(member.view);
          }
        }
        // restoreState refuses a snapshot from another mode, which is exactly the case where no structure can be
        // replayed: those windows keep their order and the destination layout shapes them.
      } else if (tiles.snapshot == nullptr || !target.layout().restoreState(*tiles.snapshot, tiles.members)) {
        for (const LayoutMember& member : tiles.members) {
          if (member.view != nullptr) {
            target.layout().insertView(member.view, static_cast<int>(target.layout().columns().size()));
          }
        }
      }
      for (View* view : contents.floats) {
        if (target.layoutMode() != LayoutMode::Stacking && view->placement().floatedByStacking()) {
          view->placement().setFloating(false, false);
        } else {
          view->floatingGeometry().restorePosition();
        }
      }
    }

    void restoreViewport(const WorkspaceContents& contents, Workspace& target) {
      if (ScrollingLayout* scrolling = target.scrollingLayout()) {
        scrolling->setScroll(contents.scroll, contents.centeredRest);
        target.clampScrollToRange();
      }
    }

    // Every transfer already handed each workspace a layout-aware replacement focus, so the remembered view is only
    // reinstated where it actually landed, and the fallback covers a workspace left with no focus at all.
    void restoreFocus(const WorkspaceContents& contents, Workspace& target) {
      if (contents.focused != nullptr && contents.focused->workspace() == &target) {
        target.setFocusedView(contents.focused);
      } else if (target.focusedView() == nullptr && target.hasViews()) {
        target.setFocusedView(target.allViews().front());
      }
    }

  } // namespace

  bool moveWindowToWorkspace(
      View& view, Workspace& target, bool follow, ScratchpadManager& scratchpads, FocusManager& focus
  ) {
    Workspace* source = view.workspace();
    const bool workspaceChanged = source != &target;
    const bool fromScratchpad = scratchpads.contains(&view);
    DesktopOutput* sourceOutput = fromScratchpad          ? scratchpads.outputFor(&view)
        : source != nullptr && source->group() != nullptr ? source->group()->output()
                                                          : nullptr;
    if (fromScratchpad && !scratchpads.restoreToWorkspace(&view, &target)) {
      return false;
    }
    const bool floating = view.placement().floating();
    const std::optional<CarriedWidth> width =
        !floating && target.scrollingLayout() != nullptr ? carriedWidth(source, view) : std::nullopt;
    if (floating) {
      view.floatingGeometry().rememberPosition();
    }
    if (!fromScratchpad) {
      view.moveToWorkspace(&target, true, LayoutAttachOrigin::MovedView); // layoutAttach self-guards on tiled()
    }
    if (workspaceChanged && !view.placement().tiled()) {
      // layoutAttach only handles tiled arrivals.
      target.exitFullscreenForIncomingView(&view);
    }
    if (width) {
      applyCarriedWidth(target, view, *width);
    }
    if (!follow) {
      if (floating) {
        view.floatingGeometry().restorePosition();
      }
      // Detaching the view already handed the source workspace's focus to a replacement, so the seat only follows
      // that replacement; a source left empty clears the keyboard focus, the way an empty workspace does elsewhere.
      // The cursor deliberately stays put: nothing travelled with the window.
      if (workspaceChanged) {
        focus.refocus(sourceOutput);
      }
      return workspaceChanged;
    }
    target.group()->activate(&target);
    if (floating) {
      view.floatingGeometry().restorePosition();
    }
    focus.focusView(&view, FocusReason::Directional);
    if (fromScratchpad) {
      scratchpads.finishRestoreTransition(view);
    }
    return workspaceChanged;
  }

  View* moveColumnToWorkspace(
      Workspace& source, Workspace& target, std::optional<wlr_direction> entering, ScratchpadManager& scratchpads,
      FocusManager& focus
  ) {
    View* focused = source.focusedView();
    if (&source == &target || focused == nullptr) {
      return nullptr;
    }
    const int columnIndex = source.layout().columnOf(focused);
    if (columnIndex < 0) {
      return moveWindowToWorkspace(*focused, target, true, scratchpads, focus) ? focused : nullptr;
    }

    // Every view transfer mutates the source layout, so rebuild from a copy.
    const Column column = source.layout().columns()[static_cast<size_t>(columnIndex)];
    // The column leaves its scratchpad as a unit; dropping membership first lets the rebuild move each window.
    if (source.scratchpad()) {
      for (View* view : column.views) {
        scratchpads.remove(view);
      }
    }

    target.exitFullscreenForIncomingView(focused);
    rebuildTransferredColumn(target, column, columnInsertIndex(target, entering));

    target.markArrange();
    target.group()->activate(&target);
    focus.focusView(focused, FocusReason::Directional);
    return focused;
  }

  View* swapWindows(Workspace& source, Workspace& target, bool followFocus, FocusManager& focus) {
    if (!source.hasViews() && !target.hasViews()) {
      return nullptr;
    }

    View* seatFocus = focus.seatWindow();
    if (seatFocus != nullptr && !seatFocus->mapped()) {
      seatFocus = nullptr;
    }
    const WorkspaceContents fromSource = contentsOf(source);
    const WorkspaceContents fromTarget = contentsOf(target);
    sendWindows(fromSource, target);
    sendWindows(fromTarget, source);
    placeWindows(fromSource, target);
    placeWindows(fromTarget, source);
    restoreViewport(fromSource, target);
    restoreViewport(fromTarget, source);
    restoreFocus(fromSource, target);
    restoreFocus(fromTarget, source);
    source.markArrange(true);
    target.markArrange(true);

    // Without `followFocus`, keep the seat on `source` and use the focus that arrived there. With it, retain the
    // previously focused view so the seat and pointer travel together. Gesture avoids revealing either target's column:
    // the restored scroll offset is what both strips must settle on.
    View* seatTarget = followFocus && seatFocus != nullptr ? seatFocus : source.focusedView();
    if (seatTarget == nullptr) {
      seatTarget = seatFocus;
    }
    if (seatTarget == nullptr) {
      return nullptr;
    }
    focus.focusView(seatTarget, FocusReason::Gesture);
    return followFocus ? seatTarget : nullptr;
  }

  void toggleWindowPinned(View& view, ScratchpadManager& scratchpads, const WorkspaceInventory& workspaces) {
    if (scratchpads.contains(&view) && !view.role().scheduledFullscreen() && !view.role().currentFullscreen()) {
      const WorkspaceGroup* group = workspaces.groupOn(scratchpads.outputFor(&view));
      Workspace* target = group != nullptr ? group->active() : nullptr;
      if (target == nullptr || !scratchpads.restoreToWorkspace(&view, target)) {
        return;
      }
    }
    view.placement().togglePinned();
  }

} // namespace umbriel
