#include "workspace/floating_arrangement.h"

#include "layout/layout.h"
#include "view/pointer_hold.h"
#include "view/size_hints.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/view_constraints.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <memory>
#include <vector>

namespace umbriel {

  bool
  arrangeFloatingWithLayout(Workspace& workspace, const PointerHold& hold, LayoutMode mode, wlr_box* focusedTarget) {
    // This action is a stacking-workspace operation; never change the live
    // workspace layout as a side effect of building the temporary layout.
    if (workspace.layoutMode() != LayoutMode::Stacking || mode == LayoutMode::Stacking || !workspace.attached()) {
      return false;
    }
    const wlr_box area = workspace.tiledArea();
    if (area.width <= 0 || area.height <= 0) {
      return false;
    }

    // Only windows that could take a region participate, the same eligibility as window-set-region. Keep the existing
    // floating stack order so non-focused windows have a stable ordering. A window the pointer is moving or resizing
    // stays with the grab, as refitFloatingMaximized and refitFloatingRegion already do.
    std::vector<View*> views;
    for (View* view : workspace.floating().order()) {
      if (view == nullptr
          || view->workspace() != &workspace
          || view->minimize().minimized()
          || !view->region().canSet()
          || hold.moves(view)
          || hold.resizes(view)) {
        continue;
      }
      views.push_back(view);
    }
    if (views.empty()) {
      return false;
    }

    // Make the focused window the first layout member. In master mode this
    // gives it the master position; in other modes it determines the first
    // insertion in the template layout.
    const auto focused = std::ranges::find(views, workspace.focusedView());
    if (focused != views.end()) {
      std::rotate(views.begin(), focused, std::next(focused));
    }

    // Leave region and maximize state *before* measuring. A maximize-to-edges
    // float would otherwise make tiledBox() return the whole area, and
    // make a scrolling template give its column the full viewport, because
    // both read View::maximizedToEdges().
    for (View* view : views) {
      view->region().forget();
      view->maximize().dropForResize();
    }

    // This layout is strictly a geometry calculator. Its lifetime ends before
    // the action returns; the workspace's stacking layout remains untouched.
    // Pin the knobs that would otherwise override insertion order or the
    // visible area:
    //  - new_becomes_master would hand the master slot to the *last* insert;
    //  - new_on_top would reverse the stack relative to insertion order;
    //  - default_display = tabbed would give a whole master stack one shared
    //    box, and stacking windows draw no tab bar to switch between them;
    //  - scrolling columns default to 0.5 viewport, so with three or more
    //    windows the strip runs past the output edge (the temporary layout has
    //    no scroll offset). Fit the strip to one viewport instead.
    ResolvedLayoutConfig temporaryConfig = workspace.layoutConfig();
    temporaryConfig.mode = mode;
    temporaryConfig.master.newBecomesMaster = false;
    temporaryConfig.master.newOnTop = false;
    temporaryConfig.tabs.defaultDisplay = ColumnDisplay::Normal;
    temporaryConfig.scrolling.defaultExtentFraction = 1.0 / static_cast<double>(views.size());
    std::unique_ptr<Layout> temporary = createLayout(mode);
    temporary->setConfig(&temporaryConfig);
    temporary->setConstraints(&viewLayoutConstraints);
    for (size_t index = 0; index < views.size(); ++index) {
      temporary->insertView(views[index], static_cast<int>(index));
    }
    temporary->arrange(area);

    bool changed = false;
    for (View* view : views) {
      // Use the same tile-to-content conversion as the normal workspace
      // presentation path, including the title-bar offset.
      wlr_box target = workspace.projection().tiledBox(view, area, temporary.get());
      if (target.width <= 0 || target.height <= 0) {
        continue;
      }

      // Floating windows honor their own client size limits. Center a capped
      // window in its assigned tile instead of stretching it to fill the tile.
      const SizeHints hints = view->role().sizeHints();
      const int width = clampWidth(target.width, hints);
      const int height = clampHeight(target.height, hints);
      target.x += (target.width - width) / 2;
      target.y += (target.height - height) / 2;
      target.width = width;
      target.height = height;

      view->floatingSize().request(target.width, target.height);
      view->presentation().beginResizeAnimation(target.width, target.height);
      view->motion().animateTo(target.x, target.y);
      view->floatingGeometry().rememberPosition();
      if (focusedTarget != nullptr && view == workspace.focusedView()) {
        *focusedTarget = target;
      }
      changed = true;
    }
    return changed;
  }

} // namespace umbriel
