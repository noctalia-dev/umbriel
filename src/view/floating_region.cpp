#include "view/floating_region.h"

#include "config/config.h"
#include "config/resolve_layout.h"
#include "core/state_events.h"
#include "view/pointer_hold.h"
#include "view/size_hints.h"
#include "view/view.h"
#include "view/view_services.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <optional>

namespace umbriel {

  FloatingRegion::FloatingRegion(View& view, const ViewServices& services)
      : m_view(view), m_events(services.session.events), m_hold(services.hold) {}

  bool FloatingRegion::available() const {
    return m_view.mapped()
        && !m_view.placement().tiled()
        && !m_view.attachment().attached()
        && !m_view.placement().ownPinned()
        && !m_view.role().scheduledFullscreen()
        && !m_view.role().currentFullscreen();
  }

  bool FloatingRegion::canSet(const Workspace* destination) const {
    const Workspace* workspace = destination != nullptr ? destination : m_view.ownWorkspace();
    return available() && workspace != nullptr && workspace->layoutMode() == LayoutMode::Stacking;
  }

  std::optional<wlr_box>
  FloatingRegion::boxFor(WindowRegion region, const wlr_box& usable, const ResolvedLayoutConfig* layout) const {
    const auto resolved = layout != nullptr ? *layout
        : m_view.ownWorkspace() != nullptr  ? m_view.ownWorkspace()->layoutConfig()
                                            : resolveGlobalLayout(config());
    const wlr_box tile =
        windowRegionBox(m_view.floatingGeometry().marginArea(usable, &resolved), region, resolved.totalGap);
    // Region placement leaves maximize-to-edges, which makes the title bar visible again.
    const int bar =
        m_view.chrome().wantsTitleBar(m_view.chrome().titleBarMode().value_or(config().appearance.titleBar.mode))
        ? m_view.chrome().titleBarStyle().height
        : 0;
    if (tile.width <= 0 || tile.height <= bar) {
      return std::nullopt;
    }
    const wlr_box content = contentBoxInTile(tile, bar);
    const SizeHints hints = m_view.role().sizeHints();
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

  bool FloatingRegion::set(WindowRegion region, std::optional<FloatingPoint> restoreOrigin) {
    if (!canSet()) {
      return false;
    }
    const auto box = boxFor(region, m_view.floatingGeometry().usableArea());
    if (!box) {
      return false;
    }
    const auto [width, height] = m_view.floatingSize().current();
    // Pending configures and animation targets already describe this placement. A repeated set must not restart
    // either transition. Maximize can retain the region while presenting a different box, so it still needs a set.
    if (m_region == region
        && !m_view.role().scheduledMaximized()
        && !m_view.maximize().toEdges()
        && !m_view.maximize().floatingMaximized()
        && box->x == m_box.x
        && box->y == m_box.y
        && box->width == m_box.width
        && box->height == m_box.height
        && m_view.motion().targetX() == box->x
        && m_view.motion().targetY() == box->y
        && width == box->width
        && height == box->height) {
      return true;
    }
    m_view.drag().resetResizePhysics();
    if (!m_region) {
      wlr_box restore = m_view.floatingGeometry().maximizeRestoreBox().value_or(
          wlr_box{.x = m_view.motion().targetX(), .y = m_view.motion().targetY(), .width = width, .height = height}
      );
      if (restoreOrigin) {
        restore.x = restoreOrigin->x;
        restore.y = restoreOrigin->y;
      }
      m_restoreBox = restore.width > 0 && restore.height > 0 ? std::optional{restore} : std::nullopt;
    }
    m_view.maximize().dropForResize();
    m_region = region;
    m_box = *box;
    m_view.floatingSize().request(box->width, box->height);
    m_view.presentation().beginResizeAnimation(box->width, box->height);
    m_view.motion().animateTo(box->x, box->y);
    m_view.chrome().syncSsdFrame();
    m_events.changed(StateEvent::Windows);
    return true;
  }

  void FloatingRegion::forget(bool keepResizePhysics) {
    if (!keepResizePhysics) {
      m_view.drag().resetResizePhysics();
    }
    if (m_region) {
      m_events.changed(StateEvent::Windows);
    }
    m_region.reset();
    m_restoreBox.reset();
    m_box = {};
  }

  void FloatingRegion::clear(bool animate) {
    if (!m_region || !available()) {
      return;
    }
    const auto restore = m_restoreBox;
    forget();
    m_view.maximize().dropForResize();
    if (!restore) {
      return;
    }
    m_view.floatingSize().request(restore->width, restore->height);
    if (animate) {
      m_view.presentation().beginResizeAnimation(restore->width, restore->height);
      m_view.motion().animateTo(restore->x, restore->y);
    } else {
      m_view.presentation().cancelSizeAnimation();
      m_view.motion().setPosition(restore->x, restore->y);
    }
    m_view.floatingGeometry().rememberPosition();
  }

  void FloatingRegion::refit() {
    if (!m_region) {
      return;
    }
    if (m_view.ownWorkspace() == nullptr || m_view.ownWorkspace()->layoutMode() != LayoutMode::Stacking) {
      // Forget without restoring: clear() would exit a visible maximize, and returning to stacking must not
      // resurrect the stale region.
      forget();
      return;
    }
    if (!available() || m_view.role().scheduledMaximized() || m_hold.moves(&m_view)) {
      return;
    }
    const auto box = boxFor(*m_region, m_view.floatingGeometry().usableArea());
    if (!box) {
      clear();
      return;
    }
    if (box->x == m_box.x && box->y == m_box.y && box->width == m_box.width && box->height == m_box.height) {
      return;
    }
    m_box = *box;
    m_view.floatingSize().request(box->width, box->height);
    m_view.motion().setPosition(box->x, box->y);
    m_view.floatingSize().syncSurfaceClip();
  }

} // namespace umbriel
