#include "workspace/window_resize.h"

#include "layout/layout.h"
#include "layout/scrolling.h"
#include "view/floating.h"
#include "view/view.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <utility>

namespace umbriel {

  namespace {

    // The focused floating window's pixel size and usable extent on one axis, as {size, extent}; nullopt when
    // unavailable.
    std::optional<std::array<int, 2>> floatingAxis(const Workspace& workspace, bool width) {
      View* view = workspace.focusedView();
      return view != nullptr ? view->floatingGeometry().axisBasis(width) : std::nullopt;
    }

    // Its size as a fraction of the usable axis; nullopt when unavailable.
    std::optional<double> floatingFraction(const Workspace& workspace, bool width) {
      View* focused = workspace.focusedView();
      return focused != nullptr ? focused->floatingGeometry().fraction(width) : std::nullopt;
    }

    // Resizes the focused floating window by usable-area fractions; an axis without a fraction keeps its current basis
    // size. False when no float is focused or the usable area is degenerate.
    bool resizeFloating(
        Workspace& workspace, const std::optional<double>& widthFrac, const std::optional<double>& heightFrac,
        bool animate = true
    ) {
      View* view = workspace.focusedView();
      return view != nullptr && view->floatingGeometry().resizeFractions(widthFrac, heightFrac, animate);
    }

    // Moves one edge of a tile `travel` layout pixels along its axis, as a pointer drag on it would.
    bool moveTiledEdge(Workspace& workspace, View& view, uint32_t edge, double travel) {
      // Resolve the edges and open the session before anything is mutated: a layout
      // that offers no boundary here, or cannot start the resize, must leave the
      // window exactly as it was, including its maximize-to-edges state.
      const uint32_t resolved = workspace.layout().sanitizeResizeEdges(&view, edge);
      if (resolved == 0) {
        return false;
      }
      const wlr_box usable = workspace.tiledArea();
      std::unique_ptr<ResizeGrab> session = workspace.layout().beginResize(&view, resolved, usable);
      if (session == nullptr) {
        return false;
      }
      if (view.maximize().toEdges()) {
        view.maximize().setToEdges(false);
      }
      // The session applies one total delta from the state it opened with, exactly like a single pointer move during a
      // drag.
      const bool horizontal = (resolved & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT)) != 0;
      session->applyDelta(horizontal ? travel : 0.0, horizontal ? 0.0 : travel, usable);
      view.maximize().setState(false);
      workspace.reevaluateFocusedColumn();
      workspace.markArrange();
      return true;
    }

    // Gives the scrolling columns of `first` and the column right after it half the viewport each, shown side by side.
    // False when the two are not neighbouring scrolling columns.
    bool halveColumns(Workspace& workspace, View& first, View& second) {
      ScrollingLayout* scrolling = workspace.scrollingLayout();
      const int column = scrolling != nullptr ? scrolling->columnOf(&first) : -1;
      if (column < 0 || scrolling->columnOf(&second) != column + 1) {
        return false;
      }
      for (View* view : {&first, &second}) {
        if (view->maximize().toEdges()) {
          view->maximize().setToEdges(false);
        }
        view->maximize().setState(false);
      }
      for (const int index : {column, column + 1}) {
        scrolling->clearFullWidthState(index);
        scrolling->setWidthFraction(index, 0.5);
      }
      const int viewport = workspace.scrollViewportExtent();
      scrolling->setScroll(scrolling->columnX(column, viewport));
      workspace.clampScrollToRange();
      workspace.markArrange();
      return true;
    }

  } // namespace

  bool cycleWidth(Workspace& workspace, int step) {
    View* focused = workspace.focusedView();
    if (focused != nullptr && focused->placement().floating()) {
      const auto axis = floatingAxis(workspace, true);
      if (!axis) {
        return false;
      }
      const auto presets =
          floatingPresets(workspace.layoutConfig().extentPresets, focused->floatingGeometry().fullFraction(true));
      const double current = presetSnappedFraction(presets, (*axis)[0], (*axis)[1]);
      return resizeFloating(workspace, nextFractionPreset(presets, current, step), std::nullopt);
    }
    if (focused != nullptr && focused->maximize().toEdges()) {
      focused->maximize().setToEdges(false);
    }
    const int column = workspace.layout().columnOf(focused);
    if (!workspace.layout().cycleWidth(column, step)) {
      return false;
    }
    focused->maximize().setState(false);
    workspace.reevaluateFocusedColumn();
    workspace.markArrange();
    return true;
  }

  bool cycleHeight(Workspace& workspace, int step) {
    View* focused = workspace.focusedView();
    if (focused != nullptr && focused->placement().floating()) {
      const auto axis = floatingAxis(workspace, false);
      if (!axis) {
        return false;
      }
      const auto presets =
          floatingPresets(workspace.layoutConfig().extentPresets, focused->floatingGeometry().fullFraction(false));
      const double current = presetSnappedFraction(presets, (*axis)[0], (*axis)[1]);
      return resizeFloating(workspace, std::nullopt, nextFractionPreset(presets, current, step));
    }
    if (focused != nullptr && focused->maximize().toEdges()) {
      focused->maximize().setToEdges(false);
    }
    if (!cycleFractionPreset(
            workspace.layoutConfig().extentPresets, workspace.layout().heightFraction(focused), step,
            [&](double fraction) { return workspace.layout().setHeightFraction(focused, fraction); },
            [&] { return workspace.layout().heightFraction(focused); }
        )) {
      return false;
    }
    focused->maximize().setState(false);
    workspace.ensureFocusedVisible();
    workspace.markArrange();
    return true;
  }

  bool setWidth(Workspace& workspace, double fraction) {
    View* focused = workspace.focusedView();
    if (focused != nullptr && focused->placement().floating()) {
      return resizeFloating(workspace, std::clamp(fraction, 0.1, 1.0), std::nullopt);
    }
    if (focused != nullptr && focused->maximize().toEdges()) {
      focused->maximize().setToEdges(false);
    }
    const int column = workspace.layout().columnOf(focused);
    if (!workspace.layout().setWidthFraction(column, fraction)) {
      return false;
    }
    focused->maximize().setState(false);
    workspace.reevaluateFocusedColumn();
    workspace.markArrange();
    return true;
  }

  bool setHeight(Workspace& workspace, double fraction) {
    View* focused = workspace.focusedView();
    if (focused != nullptr && focused->placement().floating()) {
      return resizeFloating(workspace, std::nullopt, std::clamp(fraction, 0.1, 1.0));
    }
    if (focused != nullptr && focused->maximize().toEdges()) {
      focused->maximize().setToEdges(false);
    }
    if (!workspace.layout().setHeightFraction(focused, fraction)) {
      return false;
    }
    focused->maximize().setState(false);
    workspace.ensureFocusedVisible();
    workspace.markArrange();
    return true;
  }

  bool modifyWidth(Workspace& workspace, double delta) {
    View* focused = workspace.focusedView();
    if (focused != nullptr && focused->placement().floating()) {
      const auto current = floatingFraction(workspace, true);
      const auto stepped =
          current ? stepFraction(*current, delta, focused->floatingGeometry().fullFraction(true)) : std::nullopt;
      return stepped && resizeFloating(workspace, stepped, std::nullopt, false);
    }
    const int column = workspace.layout().columnOf(focused);
    if (column < 0) {
      return false;
    }
    // Clamp here, not in the layouts: ScrollingLayout clamps internally but DwindleLayout does not.
    const ScrollingLayout* scrolling = workspace.scrollingLayout();
    const double current = scrolling != nullptr
        ? scrolling->steppableWidthFraction(column, workspace.scrollViewportExtent())
        : workspace.layout().widthFraction(column);
    const auto stepped = stepFraction(current, delta, workspace.layout().maxExtentFraction());
    return stepped && setWidth(workspace, *stepped);
  }

  bool modifyHeight(Workspace& workspace, double delta) {
    View* focused = workspace.focusedView();
    if (focused != nullptr && focused->placement().floating()) {
      const auto current = floatingFraction(workspace, false);
      const auto stepped =
          current ? stepFraction(*current, delta, focused->floatingGeometry().fullFraction(false)) : std::nullopt;
      return stepped && resizeFloating(workspace, std::nullopt, stepped, false);
    }
    // Clamp here, not in the layouts: DwindleLayout does not clamp the overall fraction.
    const auto stepped = stepFraction(workspace.layout().heightFraction(focused), delta, 1.0);
    return stepped && setHeight(workspace, *stepped);
  }

  bool resizeEdge(Workspace& workspace, uint32_t edges, double delta) {
    View* view = workspace.focusedView();
    if (view == nullptr) {
      return false;
    }
    const bool horizontal = (edges & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT)) != 0;
    const bool vertical = (edges & (WLR_EDGE_TOP | WLR_EDGE_BOTTOM)) != 0;
    if (horizontal == vertical) {
      // One axis exactly: a corner or an empty mask is not something this action
      // can express, so refuse instead of half-applying it.
      return false;
    }
    if (view->placement().floating()) {
      // No arrange here: it would re-clamp the float against the client's pre-resize committed size.
      view->floatingGeometry().resizeEdge(edges, delta);
      return true;
    }
    // A left or top edge travels against the axis, so growing from there moves in
    // the negative direction.
    const bool outwardNegative = (edges & (WLR_EDGE_LEFT | WLR_EDGE_TOP)) != 0;
    const wlr_box usable = workspace.tiledArea();
    const double pixels = delta * (horizontal ? usable.width : usable.height);
    return moveTiledEdge(workspace, *view, edges, outwardNegative ? -pixels : pixels);
  }

  bool moveSplit(Workspace& workspace, double dx, double dy) {
    View* view = workspace.focusedView();
    if (view == nullptr || !view->placement().tiled() || view->role().scheduledFullscreen()) {
      return false;
    }
    const wlr_box usable = workspace.tiledArea();
    const auto moveDivider = [&](double travel, uint32_t start, uint32_t end, bool horizontal) {
      if (travel == 0.0) {
        return false;
      }
      const auto session =
          workspace.layout().beginSplitResize(view, travel < 0 ? start : end, travel < 0 ? end : start, usable);
      if (session == nullptr) {
        return false;
      }
      session->applyDelta(horizontal ? travel * usable.width : 0.0, horizontal ? 0.0 : travel * usable.height, usable);
      return true;
    };
    const bool movedX = moveDivider(dx, WLR_EDGE_LEFT, WLR_EDGE_RIGHT, true);
    const bool movedY = moveDivider(dy, WLR_EDGE_TOP, WLR_EDGE_BOTTOM, false);
    if (!movedX && !movedY) {
      return false;
    }
    if (view->maximize().toEdges()) {
      view->maximize().setToEdges(false, true, false);
    }
    const int column = workspace.layout().columnOf(view);
    view->maximize().setState(column >= 0 && workspace.layout().isFullWidth(column));
    workspace.reevaluateFocusedColumn();
    workspace.markArrange();
    return true;
  }

  void evenOutTiledEdge(Workspace& workspace, View& view, uint32_t edge, View& across) {
    const bool horizontal = (edge & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT)) != 0;
    const bool towardsEnd = (edge & (WLR_EDGE_RIGHT | WLR_EDGE_BOTTOM)) != 0;
    View& before = towardsEnd ? view : across;
    View& after = towardsEnd ? across : view;
    if (halveColumns(workspace, before, after)) {
      return;
    }
    const wlr_box beforeBox = workspace.layout().tileBox(&before);
    const wlr_box afterBox = workspace.layout().tileBox(&after);
    const double difference = horizontal ? afterBox.width - beforeBox.width : afterBox.height - beforeBox.height;
    const double travel =
        difference / workspace.layout().sizeDifferencePerTravel(horizontal ? WLR_EDGE_LEFT : WLR_EDGE_TOP);
    // Moving the later tile's start edge trades size between the two; where the layout cannot move it, the earlier
    // tile's end edge is the same boundary.
    if (!moveTiledEdge(workspace, after, horizontal ? WLR_EDGE_LEFT : WLR_EDGE_TOP, travel)) {
      moveTiledEdge(workspace, before, horizontal ? WLR_EDGE_RIGHT : WLR_EDGE_BOTTOM, travel);
    }
  }

  void stretchTiledEdge(Workspace& workspace, View& view, uint32_t edge) {
    if (workspace.scrollingLayout() == nullptr) {
      return;
    }
    const bool horizontal = (edge & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT)) != 0;
    const bool towardsEnd = (edge & (WLR_EDGE_RIGHT | WLR_EDGE_BOTTOM)) != 0;
    const auto span = [horizontal](const wlr_box& box) {
      return horizontal ? std::pair{box.x, box.x + box.width} : std::pair{box.y, box.y + box.height};
    };
    const auto [start, end] = span(workspace.projection().scrolledTileBox(&view));
    const auto [areaStart, areaEnd] = span(workspace.tiledArea());
    const int pad = workspace.layoutConfig().edgePad;
    const int space = towardsEnd ? areaEnd - pad - end : start - areaStart - pad;
    const int column = workspace.layout().columnOf(&view);
    const double width = workspace.layout().widthFraction(column);
    if (space <= 0
        || !moveTiledEdge(workspace, view, edge, towardsEnd ? space : -space)
        || width >= 1.0
        || workspace.layout().widthFraction(column) < 1.0) {
      return;
    }
    // A stretch that fills the width is a maximize, so unmaximizing gives the column its old width back.
    workspace.layout().setWidthFraction(column, width);
    workspace.setColumnFullWidth(view, true, true);
  }

} // namespace umbriel
