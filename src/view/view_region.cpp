#include "config/config.h"
#include "config/resolve_layout.h"
#include "core/state_events.h"
#include "view/pointer_hold.h"
#include "view/size_hints.h"
#include "view/view.h"
#include "view/view_internal.h"
#include "view/view_services.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <optional>

namespace umbriel {
  bool View::canUseRegionGeometry() const {
    return m_mapped && !m_tiled && !attached() && !m_pinned && !scheduledFullscreen() && !currentFullscreen();
  }

  bool View::canSetRegion(const Workspace* destination) const {
    const Workspace* workspace = destination != nullptr ? destination : m_workspace;
    return canUseRegionGeometry() && workspace != nullptr && workspace->layoutMode() == LayoutMode::Stacking;
  }

  std::optional<wlr_box>
  View::floatingRegionBox(WindowRegion region, const wlr_box& usable, const ResolvedLayoutConfig* layout) const {
    const auto resolved = layout != nullptr ? *layout
        : m_workspace != nullptr            ? m_workspace->layoutConfig()
                                            : resolveGlobalLayout(config());
    const wlr_box tile = windowRegionBox(floatingMarginArea(usable, &resolved), region, resolved.totalGap);
    // Region placement leaves maximize-to-edges, which makes the title bar visible again.
    const int bar =
        wantsTitleBar(m_titleBarMode.value_or(config().appearance.titleBar.mode)) ? m_titleBarStyle.height : 0;
    if (tile.width <= 0 || tile.height <= bar) {
      return std::nullopt;
    }
    const wlr_box content = contentBoxInTile(tile, bar);
    const SizeHints hints = sizeHints();
    if (hints.minWidth > content.width || hints.minHeight > content.height) {
      return std::nullopt;
    }
    const int width = clampWidth(content.width, hints);
    const int height = clampHeight(content.height, hints);
    return wlr_box{
        .x = content.x + (content.width - width) / 2,
        .y = content.y + (content.height - height) / 2,
        .width = width,
        .height = height,
    };
  }

  bool View::setRegion(WindowRegion region, std::optional<FloatingPoint> restoreOrigin) {
    if (!canSetRegion()) {
      return false;
    }
    const auto box = floatingRegionBox(region, floatingUsableArea());
    if (!box) {
      return false;
    }
    const auto [width, height] = floatingSize();
    // Pending configures and animation targets already describe this placement. A repeated set must not restart
    // either transition. Maximize can retain the region while presenting a different box, so it still needs a set.
    if (m_region == region
        && !scheduledMaximized()
        && !m_maximizedToEdges
        && !m_floatingMaximized
        && box->x == m_regionBox.x
        && box->y == m_regionBox.y
        && box->width == m_regionBox.width
        && box->height == m_regionBox.height
        && layoutTargetX() == box->x
        && layoutTargetY() == box->y
        && width == box->width
        && height == box->height) {
      return true;
    }
    resetResizePhysics();
    if (!m_region) {
      wlr_box restore = m_maximizeRestoreBox.value_or(
          wlr_box{.x = layoutTargetX(), .y = layoutTargetY(), .width = width, .height = height}
      );
      if (restoreOrigin) {
        restore.x = restoreOrigin->x;
        restore.y = restoreOrigin->y;
      }
      m_regionRestoreBox = restore.width > 0 && restore.height > 0 ? std::optional{restore} : std::nullopt;
    }
    dropMaximizedForResize();
    m_region = region;
    m_regionBox = *box;
    requestFloatingSize(box->width, box->height);
    beginResizeAnimation(box->width, box->height);
    animateTo(box->x, box->y);
    syncSsdFrame();
    m_services.session.events.changed(StateEvent::Windows);
    return true;
  }

  void View::clearRegionState(bool keepResizePhysics) {
    if (!keepResizePhysics) {
      resetResizePhysics();
    }
    if (m_region) {
      m_services.session.events.changed(StateEvent::Windows);
    }
    m_region.reset();
    m_regionRestoreBox.reset();
    m_regionBox = {};
  }

  void View::clearRegion(bool animate) {
    if (!m_region || !canUseRegionGeometry()) {
      return;
    }
    const auto restore = m_regionRestoreBox;
    clearRegionState();
    dropMaximizedForResize();
    if (!restore) {
      return;
    }
    requestFloatingSize(restore->width, restore->height);
    if (animate) {
      beginResizeAnimation(restore->width, restore->height);
      animateTo(restore->x, restore->y);
    } else {
      cancelSizeAnimation();
      setPosition(restore->x, restore->y);
    }
    rememberFloatingPosition();
  }

  void View::refitFloatingRegion() {
    if (!m_region) {
      return;
    }
    if (m_workspace == nullptr || m_workspace->layoutMode() != LayoutMode::Stacking) {
      // Forget without restoring: clearRegion() would exit a visible maximize, and returning to stacking must not
      // resurrect the stale region.
      clearRegionState();
      return;
    }
    if (!canUseRegionGeometry() || scheduledMaximized() || m_services.hold.moves(this)) {
      return;
    }
    const auto box = floatingRegionBox(*m_region, floatingUsableArea());
    if (!box) {
      clearRegion();
      return;
    }
    if (box->x == m_regionBox.x
        && box->y == m_regionBox.y
        && box->width == m_regionBox.width
        && box->height == m_regionBox.height) {
      return;
    }
    m_regionBox = *box;
    requestFloatingSize(box->width, box->height);
    setPosition(box->x, box->y);
    syncFloatingSurfaceClip();
  }
} // namespace umbriel
