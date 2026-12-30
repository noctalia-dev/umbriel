#include "workspace/tile_projection.h"

#include "layout/scrolling.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "scene/ssd_frame_geometry.h"
#include "view/pointer_hold.h"
#include "view/size_hints.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <cmath>

namespace umbriel {

  namespace {
    void shiftByScrollPresentation(wlr_box& box, const Layout& layout, const View* view, bool vertical) {
      if (layout.mode() != LayoutMode::Scrolling || view == nullptr || layout.columnOf(view) < 0) {
        return;
      }
      const auto& scrolling = static_cast<const ScrollingLayout&>(layout);
      const int offset = static_cast<int>(std::lround(scrolling.scrollPresentationOffset()));
      (vertical ? box.y : box.x) += offset;
    }
  } // namespace

  wlr_box TileProjection::tiledBox(const View* view, const wlr_box& usable, const Layout* layout) const {
    wlr_box target = (layout != nullptr ? *layout : m_workspace.layout()).targetBox(view);
    if (view == nullptr || !view->maximize().toEdges()) {
      return contentBoxInTile(target, view != nullptr ? view->chrome().titleBarHeight() : 0);
    }
    if (m_workspace.scrollingLayout() != nullptr) {
      const bool vertical = m_workspace.scrollingVertical();
      const wlr_box tiled = applyLayoutStruts(usable, m_workspace.layoutConfig().struts);
      if (vertical) {
        target.x = usable.x;
        target.y = usable.y + target.y - tiled.y;
      } else {
        target.y = usable.y;
        target.x = usable.x + target.x - tiled.x;
      }
    } else {
      target.x = usable.x;
      target.y = usable.y;
    }
    target.width = usable.width;
    target.height = usable.height;
    return contentBoxInTile(target, view->chrome().titleBarHeight());
  }

  wlr_box TileProjection::tiledBox(const View* view, const Layout* layout) const {
    return tiledBox(view, m_workspace.usableArea(), layout);
  }

  wlr_box TileProjection::fullscreenBox(const View* view, const Layout* layout) const {
    wlr_box outputBox{};
    if (m_workspace.output() == nullptr) {
      return outputBox;
    }
    wlr_output_layout_get_box(m_outputs.layout(), m_workspace.output()->wlr(), &outputBox);
    const Layout& source = layout != nullptr ? *layout : m_workspace.layout();
    const auto* scrolling =
        source.mode() == LayoutMode::Scrolling ? static_cast<const ScrollingLayout*>(&source) : nullptr;
    const int column = source.columnOf(view);
    if (scrolling == nullptr || column < 0) {
      return outputBox;
    }
    // A fullscreen member of the strip stays anchored to its own column, so scrolling still carries it off-screen.
    const bool vertical = m_workspace.scrollingVertical();
    const int position = (vertical ? outputBox.y : outputBox.x)
        + scrolling->columnX(column, m_workspace.scrollViewportExtent())
        + m_workspace.layoutConfig().edgePad
        - scrolling->scrollPresentationBase();
    if (vertical) {
      outputBox.y = position;
    } else {
      outputBox.x = position;
    }
    return outputBox;
  }

  wlr_box TileProjection::scrolledBox(const View* view, const Layout* layout) const {
    const Layout& source = layout != nullptr ? *layout : m_workspace.layout();
    wlr_box box =
        view != nullptr && view->role().scheduledFullscreen() ? fullscreenBox(view, &source) : tiledBox(view, &source);
    shiftByScrollPresentation(box, source, view, m_workspace.scrollingVertical());
    return box;
  }

  wlr_box TileProjection::scrolledSlot(const View* view) const {
    wlr_box box = m_workspace.layout().targetBox(view);
    shiftByScrollPresentation(box, m_workspace.layout(), view, m_workspace.scrollingVertical());
    return box;
  }

  wlr_box TileProjection::scrolledTileBox(const View* view) const {
    wlr_box box = m_workspace.layout().tileBox(view);
    shiftByScrollPresentation(box, m_workspace.layout(), view, m_workspace.scrollingVertical());
    return box;
  }

  void TileProjection::sync(View* view) {
    if (view == nullptr || !view->mapped() || m_workspace.output() == nullptr) {
      return;
    }
    // A window under an interactive move spans outputs unclipped; leave it as presentGrabbedViewSpanning set it
    // (re-deriving presentation mid-drag flickers A<->B).
    if (m_hold.moves(view)) {
      return;
    }
    DesktopOutput* output = m_workspace.output();
    wlr_box outputBox{};
    wlr_output_layout_get_box(m_outputs.layout(), output->wlr(), &outputBox);
    wlr_box usable = output->usableArea();
    if (usable.width <= 0 || usable.height <= 0) {
      usable = outputBox;
    }

    // Position from the node's CURRENT position, not the layout target: during position animations (column swaps, drag
    // drops) the node lags the target, and presentation derived from the target lands displaced on screen (cut-off
    // borders that reappear as the window settles).
    const int nodeX = view->motion().layoutX();
    const int nodeY = view->motion().layoutY();

    // Each case only decides the region the view occupies; everything after is common. Keeping that region off the
    // neighbouring output is the job of the output's clipped scene roots, not of this function.
    wlr_box target{};
    // A scratchpad shows and hides its windows one by one, so its own visibility flag never applies.
    const bool normallyVisible = view->placement().pinned()
        || (m_workspace.scratchpad() ? view->onActiveWorkspace()
                                     : (m_workspace.active() || m_workspace.transition().active()));

    if (view->placement().pinned()) {
      // Pinned views have no workspace slide, but retain pending resize targets.
      const auto [width, height] = view->floatingSize().current();
      target = {nodeX, nodeY, width, height};
    } else {
      // The overview presents hidden workspaces for its cards, but never a pad's; a hiding pad member keeps its fade.
      if (!normallyVisible && (m_workspace.scratchpad() || !m_workspace.onShow())) {
        return;
      }

      if (view->role().scheduledFullscreen()) {
        // A tiled transfer can be between layouts; its next arrange still owns the position.
        if (!view->placement().tiled() && m_workspace.layout().columnOf(view) < 0) {
          view->fullscreen().applyLayout();
          view->setNodeEnabled(normallyVisible);
          return;
        }
        // Fullscreen covers the output and draws no decorations.
        target = {nodeX, nodeY, outputBox.width, outputBox.height};
      } else {
        // Floating views keep a pending requested size after a drag ends, until the client redraws. Tiled views
        // follow the box the layout assigned them.
        const bool inLayout = m_workspace.layout().columnOf(view) >= 0;
        const auto [floatingWidth, floatingHeight] = view->floatingSize().current();
        const wlr_box sized = inLayout ? tiledBox(view, usable)
                                       : wlr_box{.x = 0, .y = 0, .width = floatingWidth, .height = floatingHeight};
        // A view that just joined the layout has no slot until the pending arrange. Presenting the empty slot would
        // erase the box it still shows, and that arrange would then place it like an opener instead of moving it.
        if (inLayout && (sized.width <= 0 || sized.height <= 0)) {
          view->setNodeEnabled(normallyVisible);
          return;
        }
        target = {nodeX, nodeY, sized.width, sized.height};
      }
    }

    view->setNodeEnabled(normallyVisible);
    view->presentation().apply(target);
  }

  std::vector<TileProjection::SizeRequest> TileProjection::planSizes(const wlr_box& usable, bool animate) {
    std::vector<SizeRequest> requests;
    for (View* view : m_workspace.allViews()) {
      if (!view->mapped() || !view->placement().tiled()) {
        continue;
      }
      if (m_workspace.layout().columnOf(view) < 0) {
        continue;
      }
      if (view->role().scheduledFullscreen()) {
        wlr_box fullArea{};
        wlr_output_layout_get_box(m_outputs.layout(), m_workspace.output()->wlr(), &fullArea);
        if (fullArea.width > 0
            && fullArea.height > 0
            && (view->role().scheduledSize().width != fullArea.width
                || view->role().scheduledSize().height != fullArea.height)) {
          view->role().configureSize(fullArea.width, fullArea.height);
        }
        if (animate) {
          view->presentation().beginResizeAnimation(fullArea.width, fullArea.height, true);
        }
        continue;
      }
      const wlr_box target = tiledBox(view, usable);
      const SizeHints hints = view->role().sizeHints();
      const int width = view->maximize().toEdges() ? target.width : clampWidth(target.width, hints);
      const int height = view->maximize().toEdges() ? target.height : clampHeight(target.height, hints);
      const SurfaceSize scheduled = view->role().scheduledSize();
      if (scheduled.width != width || scheduled.height != height) {
        requests.push_back({.view = view, .width = width, .height = height});
      }
    }
    return requests;
  }

  void TileProjection::present(const wlr_box& usable, bool animate) {
    // Plan size requests before presenting the new layout. A close barrier may need to retain both the old box and the
    // old client buffer until windows_out finishes. A client whose committed geometry never matches a stable configure
    // (Chromium CSD) must not replay its resize on every focus arrange.
    const std::vector<SizeRequest> requests = planSizes(usable, animate);
    const bool onShow = m_workspace.onShow();
    if (onShow) {
      placeViews(usable, animate);
    } else if (ScrollingLayout* scrolling = m_workspace.scrollingLayout(); scrolling != nullptr) {
      static_cast<void>(scrolling->consumeReleasedScrollOffset());
    }
    for (const SizeRequest& request : requests) {
      request.view->presentation().requestTiledSize(request.width, request.height);
      if (onShow) {
        sync(request.view);
      }
    }
  }

  // One positioning path for every layout: targets already include any layout-specific offset, and each view animates
  // or snaps itself.
  void TileProjection::placeViews(const wlr_box& usable, bool animate) {
    // Floating windows are clamped to the grabbable margin only when the area
    // that bounds them changed: an arrange driven by anything else (a focus
    // reveal putting the strip on show, a window opening) must never
    // reposition them.
    const bool usableChanged = !wlr_box_equal(&usable, &m_lastArea);
    m_lastArea = usable;

    double releasedScrollOffset = 0.0;
    const bool verticalScroll = m_workspace.scrollingVertical();
    if (ScrollingLayout* scrolling = m_workspace.scrollingLayout(); scrolling != nullptr) {
      releasedScrollOffset = scrolling->consumeReleasedScrollOffset();
    }

    // Fullscreen and floating views position themselves. Established tiled members share windows_move below, while an
    // opening tiled lifecycle view is presented directly at its final slot.
    for (View* view : m_workspace.allViews()) {
      if (!view->mapped()) {
        continue;
      }
      if (view->role().scheduledFullscreen()) {
        // Fullscreen openers bypass tiled admission, including a request received before the first tiled arrange.
        view->fade().resumeTiledOpening();
        const wlr_box target = fullscreenBox(view);
        if (view->fade().fullscreenOpening()) {
          // windows_in carries the node while the opener scales inside this box; the layout keeps only the target.
          view->motion().setLayoutTarget(target.x, target.y);
          view->presentation().presentBox(target);
          continue;
        }
        if (animate) {
          if (releasedScrollOffset != 0.0
              && view->placement().tiled()
              && m_workspace.layout().columnOf(view) >= 0
              && view->motion().positioned()
              && (view->onActiveWorkspace() || m_workspace.inOverview())) {
            view->motion().shiftPresented(
                verticalScroll ? 0.0 : releasedScrollOffset, verticalScroll ? releasedScrollOffset : 0.0
            );
          }
          view->motion().animateTo(target.x, target.y);
        } else {
          view->motion().setPosition(target.x, target.y);
        }
        sync(view);
        continue;
      }

      if (m_workspace.layout().columnOf(view) < 0) {
        // Floating (non-fullscreen): clip + enable against the home output.
        if (usableChanged) {
          view->floatingGeometry().clampPosition();
        }
        sync(view);
      }
    }
    m_workspace.reflow().start(usable, animate, releasedScrollOffset);
  }

} // namespace umbriel
