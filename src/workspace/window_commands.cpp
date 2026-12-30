#include "workspace/window_commands.h"

#include "layout/dwindle.h"
#include "layout/layout.h"
#include "layout/master.h"
#include "layout/scrolling.h"
#include "scene/desktop_output.h"
#include "scene/node.h"
#include "scene/presentation_coords.h"
#include "view/view.h"
#include "workspace/window_focus.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <vector>

namespace umbriel {

  namespace {

    bool moveLaneAlongStrip(Workspace& workspace, int step) {
      View* focused = workspace.focusedView();
      View* destination = windowAlongStrip(workspace, step);
      if (destination == nullptr) {
        return false;
      }
      const int current = workspace.layout().columnOf(focused);
      const int target = workspace.layout().columnOf(destination);
      if (current < 0 || target < 0 || target >= static_cast<int>(workspace.layout().columns().size())) {
        return false;
      }
      workspace.layout().moveColumn(current, target);
      workspace.revealMovedFocusedColumn(current);
      workspace.markArrange();
      return true;
    }

    bool moveWithinLane(Workspace& workspace, int step) {
      View* focused = workspace.focusedView();
      workspace.flushArrange();
      if (!workspace.layout().moveViewVertical(focused, step)) {
        return false;
      }
      workspace.markArrange();
      return true;
    }

    bool moveTileHorizontally(Workspace& workspace, int step) {
      View* focused = workspace.focusedView();
      workspace.endCovering();
      if (DwindleLayout* dwindle = workspace.dwindleLayout()) {
        if (!dwindle->moveView(focused, true, step)) {
          return false;
        }
        workspace.markArrange();
        return true;
      }
      if (workspace.scrollingVertical()) {
        return moveWithinLane(workspace, step);
      }
      return expelWindow(workspace, step) || consumeWindow(workspace, step);
    }

  } // namespace

  bool moveWindowTowards(Workspace& workspace, wlr_direction direction) {
    const int step = stepOf(direction);
    if (View* focused = workspace.focusedView(); focused != nullptr && focused->placement().floating()) {
      return focused->floatingGeometry().moveToEdge(
          isHorizontal(direction) ? (step < 0 ? WLR_EDGE_LEFT : WLR_EDGE_RIGHT)
                                  : (step < 0 ? WLR_EDGE_TOP : WLR_EDGE_BOTTOM)
      );
    }
    if (isHorizontal(direction)) {
      return moveTileHorizontally(workspace, step);
    }
    workspace.endCovering();
    return workspace.scrollingVertical() ? moveLaneAlongStrip(workspace, step) : moveWithinLane(workspace, step);
  }

  bool moveColumn(Workspace& workspace, int step) {
    // Dwindle has no columns to carry, so a column move is the window move.
    if (workspace.dwindleLayout() != nullptr) {
      const View* focused = workspace.focusedView();
      return (focused == nullptr || !focused->placement().floating()) && moveTileHorizontally(workspace, step);
    }
    return workspace.scrollingVertical() ? moveWithinLane(workspace, step) : moveLaneAlongStrip(workspace, step);
  }

  bool moveColumnToEnd(Workspace& workspace, int step) {
    const View* focused = workspace.focusedView();
    if (focused == nullptr) {
      return false;
    }
    workspace.endCovering();
    const int current = workspace.layout().columnOf(focused);
    const int target = step < 0 ? 0 : static_cast<int>(workspace.layout().columns().size()) - 1;
    if (current < 0 || current == target) {
      return false;
    }
    workspace.layout().moveColumn(current, target);
    workspace.revealMovedFocusedColumn(current);
    workspace.markArrange();
    return true;
  }

  bool consumeWindow(Workspace& workspace, int step) {
    View* focused = workspace.focusedView();
    workspace.flushArrange();
    if (!workspace.layout().consume(focused, step)) {
      return false;
    }
    workspace.ensureFocusedVisible();
    workspace.markArrange();
    return true;
  }

  bool consumeNeighbor(Workspace& workspace, int step) {
    View* focused = workspace.focusedView();
    if (!workspace.layout().consumeFrom(focused, step)) {
      return false;
    }
    workspace.ensureFocusedVisible();
    workspace.markArrange();
    return true;
  }

  bool expelWindow(Workspace& workspace, int step) {
    View* focused = workspace.focusedView();
    // Expel splits the window out inside the layout, without a detach, so release the column-wide effect here.
    if (focused != nullptr) {
      focused->alone().releaseColumnWide();
    }
    if (!workspace.layout().expel(focused, step)) {
      return false;
    }
    workspace.ensureFocusedVisible();
    workspace.markArrange();
    return true;
  }

  bool swapInCycle(Workspace& workspace, int step) {
    View* window = workspace.focusedView();
    workspace.endCovering();
    std::vector<View*> ring;
    for (const Column& column : workspace.layout().columns()) {
      ring.insert(ring.end(), column.views.begin(), column.views.end());
    }
    if (ring.size() < 2) {
      return false;
    }

    const auto focused = std::ranges::find(ring, window);
    if (focused == ring.end()) {
      return false;
    }
    const auto index = static_cast<std::ptrdiff_t>(focused - ring.begin());
    const auto count = static_cast<std::ptrdiff_t>(ring.size());
    const auto target = (index + step % count + count) % count;
    if (!workspace.layout().swapViews(window, ring[static_cast<size_t>(target)])) {
      return false;
    }
    workspace.markArrange();
    workspace.ensureFocusedVisible();
    return true;
  }

  bool swapTowards(Workspace& workspace, wlr_direction direction) {
    View* focused = workspace.focusedView();
    workspace.endCovering();
    workspace.flushArrange();
    // Geometry only: the focus memory directional focus applies could pick a diagonal tile.
    std::vector<LayoutTarget> targets;
    for (const Column& column : workspace.layout().columns()) {
      for (View* view : column.views) {
        // A hidden tab shares the box of the tab on show, so only the one on show is a neighbor on screen.
        if (hiddenTab(column, view)) {
          continue;
        }
        const wlr_box box = workspace.layout().targetBox(view);
        targets.push_back({.view = view, .x = box.x, .y = box.y, .width = box.width, .height = box.height});
      }
    }
    View* target = directionalNeighbor(targets, focused, isHorizontal(direction), stepOf(direction));
    if (target == nullptr || !workspace.layout().swapViews(focused, target)) {
      return false;
    }
    workspace.markArrange();
    workspace.ensureFocusedVisible();
    return true;
  }

  bool changeMasterCount(Workspace& workspace, int step) {
    MasterStackLayout* master = workspace.masterLayout();
    if (master == nullptr || !(step > 0 ? master->promoteFromStack() : master->demoteToStack())) {
      return false;
    }
    workspace.markArrange();
    return true;
  }

  bool toggleDwindleSplit(Workspace& workspace) {
    View* focused = workspace.focusedView();
    DwindleLayout* dwindle = workspace.dwindleLayout();
    if (dwindle == nullptr || !dwindle->toggleSplit(focused)) {
      return false;
    }
    workspace.markArrange();
    return true;
  }

  bool centerColumn(Workspace& workspace) {
    View* focused = workspace.focusedView();
    ScrollingLayout* scrolling = workspace.scrollingLayout();
    if (scrolling == nullptr || focused == nullptr) {
      return false;
    }
    const int column = scrolling->columnOf(focused);
    if (!scrolling->centerColumn(column, workspace.scrollViewportExtent())) {
      return false;
    }
    workspace.markArrange();
    return true;
  }

  bool scrollStrip(Workspace& workspace, double distance) {
    ScrollingLayout* scrolling = workspace.scrollingLayout();
    if (scrolling == nullptr || !workspace.attached() || workspace.group()->output() == nullptr) {
      return false;
    }
    const double from = scrolling->scroll();
    const double to =
        std::clamp(from + distance, 0.0, static_cast<double>(scrolling->maxScroll(workspace.scrollViewportExtent())));
    if (to == from) {
      return false;
    }
    scrolling->setScroll(to);
    workspace.markArrange();
    return true;
  }

  bool toggleMaximize(Workspace& workspace) {
    View* focused = workspace.focusedView();
    if (focused != nullptr && focused->maximize().toEdges()) {
      focused->maximize().setToEdges(false);
    }
    if (focused != nullptr && focused->mapped() && focused->placement().floating()) {
      // A float owns no column, so the full-width analogue is filling the usable
      // area, matching what default_maximize gives a float at map time.
      // Fullscreen already covers the output and owns the geometry: toggling
      // under it would capture a fullscreen-sized restore box and leave the
      // maximized flag inverted once fullscreen is dropped.
      if (focused->role().scheduledFullscreen()) {
        return false;
      }
      focused->maximize().toggle();
      return true;
    }
    const int column = workspace.layout().columnOf(focused);
    if (column < 0) {
      return false;
    }
    const ScrollingLayout* scrolling = workspace.scrollingLayout();
    const bool maximized =
        scrolling != nullptr ? scrolling->widthMaximized(column) : workspace.layout().maximizedView() == focused;
    workspace.setColumnFullWidth(*focused, !maximized, true);
    return true;
  }

  bool toggleMaximizeToEdges(Workspace& workspace) {
    View* focused = workspace.focusedView();
    if (focused == nullptr || !focused->mapped()) {
      return false;
    }
    focused->maximize().toggleToEdges();
    return true;
  }

  bool toggleFullscreen(Workspace& workspace) {
    View* focused = workspace.focusedView();
    if (focused == nullptr || !focused->mapped()) {
      return false;
    }

    View* target = focused;
    if (!target->placement().pinned()
        && !target->role().scheduledFullscreen()
        && !(target->placement().floating() && workspace.floatingLayerRaised())
        && !workspace.liftedAboveFullscreen(target)
        && workspace.group() != nullptr
        && workspace.group()->output() != nullptr) {
      const wlr_box outputBox = workspace.group()->output()->layoutBox();
      const wlr_box focusedBox = roundedBox(target->motion().presentedBox());
      wlr_box focusedVisible{};
      if (wlr_box_intersection(&focusedVisible, &focusedBox, &outputBox)) {
        // A newly mapped window can own focus while an older fullscreen window
        // still covers it from the higher fullscreen scene layer. In that
        // state the action follows what the user can see: leave the obscuring
        // fullscreen instead of fullscreening the hidden focused window.
        wlr_scene_node* fullscreenNode = nullptr;
        wl_list_for_each_reverse(fullscreenNode, &workspace.fullscreenTree()->children, link) {
          SceneNode* sceneNode = sceneNodeFrom(fullscreenNode->data);
          if (sceneNode == nullptr || sceneNode->kind != SceneNodeKind::View) {
            continue;
          }
          auto* candidate = static_cast<View*>(sceneNode);
          if (candidate == target
              || !candidate->mapped()
              || !candidate->onActiveWorkspace()
              || !candidate->role().scheduledFullscreen()) {
            continue;
          }
          const wlr_box fullscreenBox = roundedBox(candidate->motion().presentedBox());
          wlr_box obscured{};
          if (wlr_box_intersection(&obscured, &fullscreenBox, &focusedVisible)
              && obscured.x == focusedVisible.x
              && obscured.y == focusedVisible.y
              && obscured.width == focusedVisible.width
              && obscured.height == focusedVisible.height) {
            target = candidate;
            break;
          }
        }
      }
    }

    target->fullscreen().toggle();
    return true;
  }

  bool toggleFloating(Workspace& workspace) {
    View* focused = workspace.focusedView();
    if (focused == nullptr || !focused->mapped()) {
      return false;
    }
    focused->placement().toggleFloating();
    return true;
  }

  bool setColumnTabbed(Workspace& workspace, std::optional<bool> tabbed) {
    View* focused = workspace.focusedView();
    TabbedContainers* containers = workspace.layout().tabbedContainers();
    const int column = containers != nullptr && focused != nullptr && focused->placement().tiled()
        ? workspace.layout().columnOf(focused)
        : -1;
    if (column < 0) {
      return false;
    }
    const bool grouped = tabGroupOf(workspace.layout().columns()[static_cast<size_t>(column)], focused) != nullptr;
    if (!containers->setTabbed(focused, tabbed.value_or(!grouped))) {
      return false;
    }
    workspace.reevaluateFocusedColumn();
    workspace.markArrange();
    return true;
  }

  bool moveTab(Workspace& workspace, int step) {
    View* focused = workspace.focusedView();
    TabbedContainers* containers = workspace.layout().tabbedContainers();
    if (containers == nullptr || focused == nullptr || !focused->placement().tiled()) {
      return false;
    }
    if (!containers->moveTab(focused, step)) {
      return false;
    }
    workspace.markArrange();
    return true;
  }

  bool setTabBar(Workspace& workspace, std::optional<bool> shown) {
    View* focused = workspace.focusedView();
    TabbedContainers* containers = workspace.layout().tabbedContainers();
    if (containers == nullptr || focused == nullptr || !focused->placement().tiled()) {
      return false;
    }
    if (!containers->setTabBar(focused, shown)) {
      return false;
    }
    // The tabs grow into the bar's space, or give it back.
    workspace.markArrange();
    return true;
  }

} // namespace umbriel
