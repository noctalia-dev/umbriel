#include "view/view_motion.h"

#include "config/config.h"
#include "core/log.h"
#include "core/state_events.h"
#include "layout/scrolling.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "view/animation_rules.h"
#include "view/pointer_hold.h"
#include "view/view.h"
#include "view/view_services.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace umbriel {

  namespace {
    constexpr Logger kLog("view");
  } // namespace

  ViewMotion::ViewMotion(View& view, const ViewServices& services)
      : m_view(view), m_events(services.session.events), m_overview(services.desktop.overview), m_hold(services.hold) {}

  void ViewMotion::setScenePosition(double x, double y, std::optional<int> anchorX, std::optional<int> anchorY) {
    // An attached dialog's frame offset belongs to its parent's ViewAttachment.
    if (m_view.attachment().attached()) {
      return;
    }
    const int ix = anchorX.value_or(static_cast<int>(std::lround(x)));
    const int iy = anchorY.value_or(static_cast<int>(std::lround(y)));
    m_fractionalX = x - ix;
    m_fractionalY = y - iy;
    m_rigid = anchorX.has_value() && anchorY.has_value();
    wlr_scene_node_set_position(&m_view.sceneTree()->node, ix, iy);
    m_view.chrome().decoration().setShadowPosition(ix, iy);
    syncFractional();
    m_view.role().placementChanged();
  }

  wlr_fbox ViewMotion::presentedBox() const {
    int lx = 0;
    int ly = 0;
    wlr_scene_node_coords(&m_view.sceneTree()->node, &lx, &ly);
    const wlr_box base{lx, ly, m_view.presentation().box().width, m_view.presentation().box().height};
    wlr_fbox box{};
    wlr_scene_node_get_presentation_box(&m_view.sceneTree()->node, &base, &box);
    return box;
  }

  void ViewMotion::syncFractional() {
    double x = m_view.attachment().attached() ? 0.0 : m_fractionalX;
    double y = m_view.attachment().attached() ? 0.0 : m_fractionalY;
    bool hasScrollOffset = false;
    if (m_view.placement().tiled() && m_view.ownWorkspace() != nullptr && !m_hold.moves(&m_view)) {
      if (const ScrollingLayout* scrolling = m_view.ownWorkspace()->scrollingLayout()) {
        const double remainder = scrolling->scrollPresentationOffset();
        if (remainder != 0.0 && scrolling->columnOf(&m_view) >= 0) {
          (m_view.ownWorkspace()->scrollingVertical() ? y : x) += remainder;
          hasScrollOffset = true;
        }
      }
    }
    const bool fractionalSize = !m_view.presentation().presentsCommittedSize();
    const double sx = fractionalSize
            && m_view.presentation().box().width > 0
            && m_view.presentation().size().width() == m_view.presentation().box().width
        ? std::max(1.0, m_view.presentation().size().fractionalWidth()) / m_view.presentation().box().width
        : 1.0;
    const double sy = fractionalSize
            && m_view.presentation().box().height > 0
            && m_view.presentation().size().height() == m_view.presentation().box().height
        ? std::max(1.0, m_view.presentation().size().fractionalHeight()) / m_view.presentation().box().height
        : 1.0;
    const bool rigid =
        (sx == 1.0 && sy == 1.0) && (m_rigid || (m_fractionalX == 0.0 && m_fractionalY == 0.0 && hasScrollOffset));
    const bool nodeOk = rigid ? wlr_scene_node_set_fractional_translation(&m_view.sceneTree()->node, x, y)
                              : wlr_scene_node_set_fractional_transform(&m_view.sceneTree()->node, x, y, sx, sy);
    if (!nodeOk || !m_view.chrome().decoration().setShadowFractionalTransform(x, y, sx, sy, rigid)) {
      kLog.error("failed to store fractional presentation");
    }
  }

  int ViewMotion::layoutX() const {
    return m_view.attachment().parent() != nullptr
        ? m_view.attachment().parent()->motion().layoutX() + m_view.sceneTree()->node.x
        : m_view.sceneTree()->node.x;
  }

  int ViewMotion::layoutY() const {
    return m_view.attachment().parent() != nullptr
        ? m_view.attachment().parent()->motion().layoutY() + m_view.sceneTree()->node.y
        : m_view.sceneTree()->node.y;
  }

  int ViewMotion::targetX() const {
    return m_view.attachment().parent() != nullptr
        ? m_view.attachment().parent()->motion().targetX() + m_view.sceneTree()->node.x
        : static_cast<int>(std::lround(m_posX.target()));
  }

  int ViewMotion::targetY() const {
    return m_view.attachment().parent() != nullptr
        ? m_view.attachment().parent()->motion().targetY() + m_view.sceneTree()->node.y
        : static_cast<int>(std::lround(m_posY.target()));
  }

  void ViewMotion::cancel() {
    // Freeze wherever the node currently sits; callers use this to take over
    // positioning (drags, layout snaps) without a jump.
    m_posX.snap(layoutX() + m_fractionalX);
    m_posY.snap(layoutY() + m_fractionalY);
  }

  void ViewMotion::setPosition(int x, int y) {
    setLayoutTarget(x, y);
    setScenePosition(x, y);
  }

  void ViewMotion::setLayoutTarget(int x, int y) {
    const bool changed = targetX() != x || targetY() != y;
    m_posX.snap(x);
    m_posY.snap(y);
    m_positioned = true;
    if (m_view.mapped() && !m_view.placement().tiled() && changed) {
      m_events.changed(StateEvent::Windows);
    }
  }

  void ViewMotion::setDragPosition(int x, int y, bool updateTarget) {
    if (updateTarget) {
      setPosition(x, y);
      return;
    }
    const bool changed = layoutX() != x || layoutY() != y;
    setScenePosition(x, y);
    if (m_view.mapped() && (!m_view.placement().tiled() || m_hold.toplevelDrag() == &m_view) && changed) {
      m_events.changed(StateEvent::Windows);
    }
  }

  void ViewMotion::animateTo(int x, int y) {
    if (m_view.mapped() && !m_view.placement().tiled() && (targetX() != x || targetY() != y)) {
      m_events.changed(StateEvent::Windows);
    }
    // First placement snaps: the node starts at the default (0,0) world origin, so animating would fly the window
    // across the layout on open. The fade-in covers the appear instead.
    const Overview& overview = m_overview;
    const bool presentedInOverview = overview.active() && m_view.ownWorkspace() != nullptr;
    if (!m_view.mapped() || (!m_view.ownWorkspaceShown() && !presentedInOverview) || !m_positioned) {
      setPosition(x, y);
      return;
    }
    const int fromX = layoutX();
    const int fromY = layoutY();
    if (fromX == x && fromY == y && m_fractionalX == 0.0 && m_fractionalY == 0.0) {
      m_posX.snap(x);
      m_posY.snap(y);
      setScenePosition(x, y);
      return;
    }
    const auto& animation = config().animation;
    const auto& move = ruledWindowsMove(m_view.rules().resolved());
    if (!animation.enabled || !move.enabled) {
      setPosition(x, y);
      return;
    }
    // Animate from wherever the node visually is, not from the last target. A running tween already sits there and
    // keeps its speed through the retarget.
    if (!m_posX.animating()) {
      m_posX.snap(fromX + m_fractionalX);
    }
    m_posX.retarget(x, move.durationMs, move.curve);
    if (!m_posY.animating()) {
      m_posY.snap(fromY + m_fractionalY);
    }
    m_posY.retarget(y, move.durationMs, move.curve);
    m_view.scheduleFrame();
  }

  void ViewMotion::shiftPresented(double dx, double dy) {
    const double x = layoutX() + m_fractionalX + dx;
    const double y = layoutY() + m_fractionalY + dy;
    setScenePosition(x, y);
    m_posX.snap(x);
    m_posY.snap(y);
  }

  ViewMotion::Grid ViewMotion::grid(const DesktopOutput* output) const {
    const wlr_box box = output != nullptr ? output->layoutBox() : wlr_box{};
    int parentX = 0;
    int parentY = 0;
    if (const wlr_scene_tree* parent = m_view.sceneTree()->node.parent; parent != nullptr) {
      wlr_scene_node_coords(&m_view.sceneTree()->node.parent->node, &parentX, &parentY);
    }
    return {
        .pixelsPerUnit = output != nullptr ? output->wlr()->scale : 1.0,
        .originX = static_cast<double>(box.x - parentX),
        .originY = static_cast<double>(box.y - parentY),
    };
  }

  ViewMotion::SizeOrigins ViewMotion::alignTo(const Grid& grid) {
    const WindowPresentation& presentation = m_view.presentation();
    const ViewPresentation& size = presentation.size();
    const wlr_box& box = presentation.box();
    const bool committed = presentation.presentsCommittedSize();
    const double shownWidth =
        !committed && size.width() == box.width ? std::max(1.0, size.fractionalWidth()) : box.width;
    const double shownHeight =
        !committed && size.height() == box.height ? std::max(1.0, size.fractionalHeight()) : box.height;
    m_alignmentX.update(m_posX, shownWidth, grid.pixelsPerUnit, grid.originX, presentation.sizeAnimating());
    m_alignmentY.update(m_posY, shownHeight, grid.pixelsPerUnit, grid.originY, presentation.sizeAnimating());

    // Size alignment uses the position endpoints, not a grid that moves on every tick.
    const auto sizeOrigins =
        [&grid](const AnimatedValue& position, double origin, double shown, const PositionPixelAlignment& alignment) {
          if (!position.animating()) {
            return ViewPresentation::PositionOrigins{origin - shown, origin - shown, origin - shown, origin - shown};
          }
          const double from =
              position.pixelAlignedCurrent(grid.pixelsPerUnit, origin, alignment.target, alignment.from);
          const double to = origin
              + alignment.target.value_or(std::round((position.target() - origin) * grid.pixelsPerUnit))
                  / grid.pixelsPerUnit;
          return ViewPresentation::PositionOrigins{
              origin - position.current(),
              origin - position.target(),
              origin - from,
              origin - to,
          };
        };
    const wlr_scene_node& node = m_view.sceneTree()->node;
    return {
        .x = sizeOrigins(m_posX, grid.originX, node.x + m_fractionalX, m_alignmentX),
        .y = sizeOrigins(m_posY, grid.originY, node.y + m_fractionalY, m_alignmentY),
    };
  }

  bool ViewMotion::tick(double nowMsec, const Grid& grid) {
    const bool movedX = m_posX.tick(nowMsec);
    const bool movedY = m_posY.tick(nowMsec);
    // A fixed-size move shares the near and far edges' rounding cells. During
    // resizing, ViewPresentation reserves the other half of the rounding margin.
    static_cast<void>(m_posX.finishPixelAlignedSpringTail(
        grid.pixelsPerUnit, grid.originX, m_alignmentX.target, m_alignmentX.from, m_alignmentX.roundingMargin
    ));
    static_cast<void>(m_posY.finishPixelAlignedSpringTail(
        grid.pixelsPerUnit, grid.originY, m_alignmentY.target, m_alignmentY.from, m_alignmentY.roundingMargin
    ));
    if (!movedX && !movedY) {
      return false;
    }
    setScenePosition(
        m_posX.pixelAlignedCurrent(grid.pixelsPerUnit, grid.originX, m_alignmentX.target, m_alignmentX.from),
        m_posY.pixelAlignedCurrent(grid.pixelsPerUnit, grid.originY, m_alignmentY.target, m_alignmentY.from)
    );
    return true;
  }

  void ViewMotion::settleOrigins(const Grid& grid, SizeOrigins& origins) const {
    // A position can settle on this tick. Keep the resize's starting origins,
    // but use the logical endpoint now actually shown by the scene node.
    const wlr_scene_node& node = m_view.sceneTree()->node;
    if (!m_posX.animating()) {
      origins.x.to = grid.originX - (node.x + m_fractionalX);
      origins.x.presentedTo = origins.x.to;
    }
    if (!m_posY.animating()) {
      origins.y.to = grid.originY - (node.y + m_fractionalY);
      origins.y.presentedTo = origins.y.to;
    }
    origins.x.animating = m_posX.animating();
    origins.y.animating = m_posY.animating();
  }

} // namespace umbriel
