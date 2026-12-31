#include "view/floating_geometry.h"

#include "config/config.h"
#include "focus/hit_test.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/desktop_outputs.h"
#include "view/pointer_hold.h"
#include "view/size_hints.h"
#include "view/view.h"
#if UMBRIEL_HAS_XWAYLAND
#include "view/xwayland_role.h"
#endif
#include "wlr.h"
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "workspace/workspace_group.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <random>
#include <ranges>
#include <vector>

namespace umbriel {

  namespace {
    wlr_box insetFloatingArea(const wlr_box& usable, const LayoutStruts& struts, int pad) {
      const wlr_box inside = applyLayoutStruts(usable, struts);
      const wlr_box inset{
          .x = inside.x + pad,
          .y = inside.y + pad,
          .width = inside.width - (2 * pad),
          .height = inside.height - (2 * pad),
      };
      return inset.width > 0 && inset.height > 0 ? inset : usable;
    }
  } // namespace

  FloatingGeometry::FloatingGeometry(
      View& view, const DesktopOutputs& outputs, ScratchpadManager& scratchpads, Overview& overview,
      const HitTest& hitTest, const PointerHold& hold
  )
      : m_view(view), m_outputs(outputs), m_scratchpads(scratchpads), m_overview(overview), m_hitTest(hitTest),
        m_hold(hold) {}

  std::optional<FloatingPoint>
  FloatingGeometry::placementPointer(const Workspace& workspace, const DesktopOutput& output) const {
    const wlr_cursor* pointer = m_outputs.pointer();
    if (!workspace.active()
        || pointer == nullptr
        || workspace.holdsFullscreenView()
        || m_overview.active()
        || wlr_output_layout_output_at(m_outputs.layout(), pointer->x, pointer->y) != output.wlr()) {
      return std::nullopt;
    }
    if (m_hitTest.viewAt(pointer->x, pointer->y).layer != nullptr) {
      return std::nullopt;
    }
    return FloatingPoint{static_cast<int>(std::floor(pointer->x)), static_cast<int>(std::floor(pointer->y))};
  }

  wlr_box FloatingGeometry::usableArea() const {
    if (m_view.ownWorkspace() != nullptr
        && m_view.ownWorkspace()->group() != nullptr
        && m_view.ownWorkspace()->group()->output() != nullptr) {
      return m_view.ownWorkspace()->group()->output()->usableArea();
    }
    if (DesktopOutput* output = m_scratchpads.outputFor(&m_view)) {
      return output->usableArea();
    }
    return m_outputs.usableAreaAt(m_view.motion().layoutX(), m_view.motion().layoutY());
  }

  wlr_box FloatingGeometry::marginArea(const wlr_box& usable, const ResolvedLayoutConfig* layout) const {
    if (layout == nullptr && m_view.ownWorkspace() != nullptr) {
      layout = &m_view.ownWorkspace()->layoutConfig();
    }
    const LayoutStruts& struts = layout != nullptr ? layout->struts : config().layout.struts;
    const int pad = layout != nullptr ? layout->edgePad : config().layoutEdgePad();
    return insetFloatingArea(usable, struts, pad);
  }

  wlr_box FloatingGeometry::maximizedBox(const wlr_box& usable, const ResolvedLayoutConfig* layout) const {
    return maximizedBox(usable, m_view.maximize().toEdges(), m_view.chrome().titleBarHeight(), layout);
  }

  wlr_box FloatingGeometry::maximizedBox(
      const wlr_box& usable, bool maximizedToEdges, int barHeight, const ResolvedLayoutConfig* layout
  ) const {
    if (usable.width <= 0 || usable.height <= 0) {
      return usable;
    }
    const wlr_box area = contentBoxInTile(maximizedToEdges ? usable : marginArea(usable, layout), barHeight);
    // A client whose maximum size is below the area (a fixed-size splash) keeps that size, centered in the area
    // rather than pinned to its corner.
    const SizeHints hints = m_view.role().sizeHints();
    const int width = std::min(area.width, clampWidth(area.width, hints));
    const int height = std::min(area.height, clampHeight(area.height, hints));
    return {
        .x = area.x + ((area.width - width) / 2),
        .y = area.y + ((area.height - height) / 2),
        .width = width,
        .height = height,
    };
  }

  wlr_box FloatingGeometry::fullBox(const wlr_box& usable) const {
    return contentBoxInTile(marginArea(usable), m_view.chrome().titleBarHeight());
  }

  wlr_box FloatingGeometry::resizeBox(const wlr_box& usable) const {
    if (m_view.maximize().toEdges()) {
      return maximizedBox(usable, false, m_view.chrome().titleBarHeight(), nullptr);
    }
    const auto [width, height] = m_view.floatingSize().current();
    return {.x = m_view.motion().targetX(), .y = m_view.motion().targetY(), .width = width, .height = height};
  }

  FloatingPoint FloatingGeometry::grabbableOrigin(FloatingPoint origin, const wlr_box& usable) const {
    return keepTitleBarReachable(
        clampFloatingOrigin(origin, m_view.role().geometry(), usable), m_view.chrome().titleBarHeight(), usable
    );
  }

  FloatingPoint FloatingGeometry::settleDrop(int x, int y) {
    if (m_view.floatingSize().sizeRequest().anchor()) {
      m_view.floatingSize().clearRequest();
    }
    const wlr_box usable = usableArea();
    const FloatingPoint settled = grabbableOrigin({x, y}, usable);
    if (settled.x != x || settled.y != y) {
      m_view.motion().animateTo(settled.x, settled.y);
    } else {
      m_view.motion().setPosition(x, y);
    }
    rememberPosition();
    return settled;
  }

  std::optional<FloatingPoint> FloatingGeometry::clampTarget(FloatingPoint origin, int width, int height, bool resize) {
    if (m_view.placement().tiled()
        || !m_view.mapped()
        || m_view.attachment().attached()
        || m_view.role().scheduledFullscreen()
        || m_view.role().scheduledMaximized()
        || m_view.presentation().sizeGrabActive()) {
      return std::nullopt;
    }
    if (m_hold.moves(&m_view)) {
      return std::nullopt;
    }
    const wlr_box usable = usableArea();
    if (usable.width <= 0 || usable.height <= 0 || width <= 0 || height <= 0) {
      return std::nullopt;
    }
    const wlr_box& geo = m_view.role().geometry();
    const wlr_box box{.x = geo.x, .y = geo.y, .width = width, .height = height};
    const FloatingPoint clamped = keepTitleBarReachable(
        resize ? clampFloatingOriginForResize(origin, box, usable, fullBox(usable))
               : clampFloatingOrigin(origin, box, usable),
        m_view.chrome().titleBarHeight(), usable
    );
    if (clamped.x == origin.x && clamped.y == origin.y) {
      return std::nullopt;
    }
    return clamped;
  }

  void FloatingGeometry::clampPosition() {
    // Mid-tween the clamp applies to where the tween is headed and retargets it. Skipping instead would spend the
    // usable-change check on a target that settles out of the margin, and the change is never re-checked.
    const bool animating = m_view.motion().posX().animating() || m_view.motion().posY().animating();
    const wlr_box& geo = m_view.role().geometry();
    const FloatingPoint origin{
        .x = animating ? m_view.motion().targetX() : m_view.motion().layoutX(),
        .y = animating ? m_view.motion().targetY() : m_view.motion().layoutY(),
    };
    if (const auto clamped = clampTarget(origin, geo.width, geo.height, false)) {
      if (animating) {
        m_view.motion().animateTo(clamped->x, clamped->y);
      } else {
        m_view.motion().setPosition(clamped->x, clamped->y);
      }
    }
  }

  void FloatingGeometry::clampPositionForSize(int width, int height) {
    const FloatingPoint origin{.x = m_view.motion().targetX(), .y = m_view.motion().targetY()};
    if (const auto clamped = clampTarget(origin, width, height, true)) {
      m_view.motion().animateTo(clamped->x, clamped->y);
    }
  }

  void FloatingGeometry::rememberPosition() {
    if (m_view.placement().tiled()) {
      return;
    }
    m_memory.rememberPositionFraction({m_view.motion().targetX(), m_view.motion().targetY()}, usableArea());
  }

  void FloatingGeometry::restorePosition(bool rememberRestored) {
    if (m_view.placement().tiled()) {
      return;
    }
    const wlr_box usable = usableArea();
    if (const std::optional<FloatingPoint> restored = m_memory.restoredOrigin(usable)) {
      // The remembered fraction is proportional, so on a smaller output it can resolve outside the grabbable margin
      // (a scale jump can leave the window fully off). Placements land inside it, and the clamped origin (where the
      // window actually is) is what gets re-anchored.
      const FloatingPoint origin = grabbableOrigin(*restored, usable);
      m_view.motion().animateTo(origin.x, origin.y);
      if (rememberRestored) {
        // Re-anchor on the new usable area so a second deliberate cross-output move lands proportionally again.
        m_memory.rememberPositionFraction(origin, usable);
      }
      return;
    }
    clampPosition();
  }

  bool FloatingGeometry::center() {
    if (!m_view.mapped()
        || m_view.placement().tiled()
        || m_view.role().scheduledFullscreen()
        || m_view.role().currentFullscreen()) {
      return false;
    }
    const wlr_box usable = usableArea();
    const wlr_box& geo = m_view.role().geometry();
    if (usable.width <= 0 || usable.height <= 0 || geo.width <= 0 || geo.height <= 0) {
      return false;
    }
    FloatingPoint origin = centeredOrigin(usable, geo.width, geo.height + m_view.chrome().titleBarHeight());
    origin.y += m_view.chrome().titleBarHeight();
    m_view.floatingSize().clearRequest();
    m_view.region().forget();
    m_view.motion().animateTo(origin.x, origin.y);
    m_memory.rememberPositionFraction(origin, usable);
    return true;
  }

  bool FloatingGeometry::moveTo(const WindowPosition& position) {
    if (!m_view.mapped()
        || m_view.placement().tiled()
        || m_view.role().scheduledFullscreen()
        || m_view.role().currentFullscreen()) {
      return false;
    }

    const wlr_box usable = usableArea();

    const auto floatingPosition = anchoredPosition(usable, position, std::nullopt);
    if (!floatingPosition) {
      return false;
    }
    m_view.floatingSize().clearRequest();
    m_view.region().forget();
    m_view.motion().animateTo(floatingPosition->x, floatingPosition->y);
    m_memory.rememberPositionFraction(*floatingPosition, usable);
    return true;
  }

  bool FloatingGeometry::moveBy(int deltaX, int deltaY) {
    if (!m_view.mapped()
        || m_view.placement().tiled()
        || m_view.role().scheduledFullscreen()
        || m_view.role().currentFullscreen()) {
      return false;
    }
    const wlr_box& geo = m_view.role().geometry();
    const wlr_box usable = usableArea();
    if (usable.width <= 0 || usable.height <= 0 || geo.width <= 0 || geo.height <= 0) {
      return false;
    }
    FloatingPoint origin = {.x = m_view.motion().targetX() + deltaX, .y = m_view.motion().targetY() + deltaY};
    origin = clampFloatingOrigin(origin, geo, usable);
    m_view.floatingSize().clearRequest();
    m_view.region().forget();
    m_view.motion().animateTo(origin.x, origin.y);
    m_memory.rememberPositionFraction(origin, usable);
    return true;
  }

  bool FloatingGeometry::moveToEdge(wlr_edges edge) {
    if (!m_view.mapped()
        || m_view.placement().tiled()
        || m_view.role().scheduledFullscreen()
        || m_view.role().currentFullscreen()) {
      return false;
    }
    const wlr_box& geo = m_view.role().geometry();
    const wlr_box usable = usableArea();
    if (usable.width <= 0 || usable.height <= 0 || geo.width <= 0 || geo.height <= 0) {
      return false;
    }
    const wlr_box area = marginArea(usable);
    const FloatingPoint current{.x = m_view.motion().targetX(), .y = m_view.motion().targetY()};
    FloatingPoint origin = current;
    switch (edge) {
    case WLR_EDGE_LEFT:
      origin.x = area.x;
      break;
    case WLR_EDGE_RIGHT:
      origin.x = area.x + area.width - geo.width;
      break;
    case WLR_EDGE_TOP:
      // The origin is the client's top; a title bar sits above it inside the margin.
      origin.y = area.y + m_view.chrome().titleBarHeight();
      break;
    case WLR_EDGE_BOTTOM:
      origin.y = area.y + area.height - geo.height;
      break;
    case WLR_EDGE_NONE:
      return false;
    }
    if (origin.x == current.x && origin.y == current.y) {
      return false;
    }
    m_view.floatingSize().clearRequest();
    m_view.region().forget();
    m_view.motion().animateTo(origin.x, origin.y);
    m_memory.rememberPositionFraction(origin, usable);
    return true;
  }

  std::optional<FloatingPoint> FloatingGeometry::anchoredPosition(
      const wlr_box& usable, const std::optional<WindowPosition>& position, const std::optional<std::array<int, 2>> size
  ) {
    if (usable.width <= 0 || usable.height <= 0) {
      return std::nullopt;
    }

    int w;
    int h;
    // Use size if provided
    if (size) {
      w = (*size)[0];
      h = (*size)[1];
    } else {
      const wlr_box& geo = m_view.role().geometry();
      w = geo.width > 0 ? geo.width : usable.width;
      h = geo.height > 0 ? geo.height : usable.height;
    }
    // Floats keep their own size; only center within the usable area.
    const int width = w;
    const int height = h;
    FloatingPoint origin = centeredOrigin(usable, width, height + m_view.chrome().titleBarHeight());
    origin.y += m_view.chrome().titleBarHeight();
    if (position) {
      origin = {.x = usable.x + position->x, .y = usable.y + position->y};
      switch (position->anchor) {
      case WindowPositionAnchor::TopLeft:
        break;
      case WindowPositionAnchor::TopRight:
        origin.x = usable.x + usable.width - width - position->x;
        break;
      case WindowPositionAnchor::BottomLeft:
        origin.y = usable.y + usable.height - height - position->y;
        break;
      case WindowPositionAnchor::BottomRight:
        origin.x = usable.x + usable.width - width - position->x;
        origin.y = usable.y + usable.height - height - position->y;
        break;
      case WindowPositionAnchor::Top:
        origin.x = usable.x + (usable.width - width) / 2 + position->x;
        break;
      case WindowPositionAnchor::Bottom:
        origin.x = usable.x + (usable.width - width) / 2 + position->x;
        origin.y = usable.y + usable.height - height - position->y;
        break;
      case WindowPositionAnchor::Left:
        origin.y = usable.y + (usable.height - height) / 2 + position->y;
        break;
      case WindowPositionAnchor::Right:
        origin.x = usable.x + usable.width - width - position->x;
        origin.y = usable.y + (usable.height - height) / 2 + position->y;
        break;
      case WindowPositionAnchor::Center:
        origin.x = usable.x + (usable.width - width) / 2 + position->x;
        origin.y = usable.y + (usable.height - height) / 2 + position->y;
        break;
      }
      origin = clampFloatingOrigin(origin, {.x = 0, .y = 0, .width = width, .height = height}, usable);
    }
    return keepTitleBarReachable(origin, m_view.chrome().titleBarHeight(), usable);
  }

  std::array<double, 2> FloatingGeometry::outputPosition(const wlr_box& box) const {
    return {
        static_cast<double>(m_view.motion().targetX() - box.x) / box.width,
        static_cast<double>(m_view.motion().targetY() - box.y) / box.height,
    };
  }

  void FloatingGeometry::restoreOutputPosition(const std::array<double, 2>& position, const DesktopOutput& output) {
    const wlr_box box = output.layoutBox();
    if (box.width <= 0 || box.height <= 0) {
      return;
    }
    m_view.motion().cancel();
    const FloatingPoint saved{
        .x = box.x + static_cast<int>(std::lround(position[0] * box.width)),
        .y = box.y + static_cast<int>(std::lround(position[1] * box.height)),
    };
    // The fractions are proportional to the output box; on another size of output the result can resolve outside the
    // grabbable margin, so the placement is clamped like any other restore.
    const FloatingPoint origin = grabbableOrigin(saved, output.usableArea());
    m_view.motion().setPosition(origin.x, origin.y);
  }

  void FloatingGeometry::rememberPosition(FloatingPoint origin) {
    m_memory.rememberPositionFraction(origin, usableArea());
  }

  void FloatingGeometry::setDefaultWidth(const ResolvedWindowRule& rule) {
    m_defaults.widthPx = rule.defaultFloatingWidthPx;
    m_defaults.width = rule.defaultFloatingWidth;
  }

  void FloatingGeometry::setDefaultHeight(const ResolvedWindowRule& rule) {
    m_defaults.heightPx = rule.defaultFloatingHeightPx;
    m_defaults.height = rule.defaultFloatingHeight;
  }

  void FloatingGeometry::setDefaults(const ResolvedWindowRule& rule) {
    setDefaultWidth(rule);
    setDefaultHeight(rule);
    m_defaults.position = rule.defaultPosition;
  }

  std::array<int, 2> FloatingGeometry::takeDefaultSize(int width, int height) {
    const wlr_box usable = usableArea();
    const SizeHints hints = m_view.role().sizeHints();
    const int border = 2 * m_view.chrome().decoration().totalBorderWidth();
    if (m_defaults.widthPx) {
      width = clampWidth(*m_defaults.widthPx, hints);
      m_defaults.widthPx.reset();
      m_defaults.width.reset();
    } else if (m_defaults.width && usable.width > 0) {
      width = clampWidth(floatingFractionSize(*m_defaults.width, usable.width, border), hints);
      m_defaults.width.reset();
    }
    if (m_defaults.heightPx) {
      height = clampHeight(*m_defaults.heightPx, hints);
      m_defaults.heightPx.reset();
      m_defaults.height.reset();
    } else if (m_defaults.height && usable.height > 0) {
      height = clampHeight(
          floatingFractionSize(*m_defaults.height, usable.height, border + m_view.chrome().titleBarHeight()), hints
      );
      m_defaults.height.reset();
    }
    return {width, height};
  }

  std::optional<FloatingPoint> FloatingGeometry::takeDefaultPosition(int width, int height) {
    if (!m_defaults.position) {
      return std::nullopt;
    }
    const auto origin = anchoredPosition(usableArea(), m_defaults.position, std::array{width, height});
    if (origin) {
      m_defaults.position.reset();
    }
    return origin;
  }

  void FloatingGeometry::applyDefaults() {
    if (!m_defaults) {
      return;
    }
    const auto [currentWidth, currentHeight] = m_view.floatingSize().current();
    const auto [width, height] = takeDefaultSize(currentWidth, currentHeight);
    const SurfaceSize scheduled = m_view.role().scheduledSize();
    if (width > 0 && height > 0 && (scheduled.width != width || scheduled.height != height)) {
      m_view.floatingSize().request(width, height);
      m_view.presentation().beginResizeAnimation(width, height);
    }
    if (const auto origin = takeDefaultPosition(width, height)) {
      m_view.motion().animateTo(origin->x, origin->y);
      rememberPosition(*origin);
    }
  }

  void FloatingGeometry::windowUnmapped() {
    m_fullscreenRestoreBox.reset();
    m_maximizeRestoreBox.reset();
    m_defaults = {};
  }

  void FloatingGeometry::place(
      const std::optional<WindowPosition>& position, std::optional<std::array<int, 2>> placementSize,
      std::optional<NewFloatingPlacement> policy
  ) {
    if (m_view.attachment().attached()) {
      return;
    }
    const wlr_box usable = usableArea();

    const bool stacking =
        m_view.ownWorkspace() != nullptr && m_view.ownWorkspace()->layoutMode() == LayoutMode::Stacking;
    DesktopOutput* output = m_view.ownWorkspace() != nullptr && m_view.ownWorkspace()->group() != nullptr
        ? m_view.ownWorkspace()->group()->output()
        : nullptr;
    if (output == nullptr
        || position
        || m_view.attachment().transientParent() != nullptr
        || m_view.role().passiveUtility()
        || m_view.role().scheduledFullscreen()
        || m_view.role().scheduledMaximized()) {
      policy.reset();
    }
    NewFloatingPlacement placement = policy.value_or(NewFloatingPlacement::Center);
    const auto restored = placement == NewFloatingPlacement::Random || placement == NewFloatingPlacement::Remaining
        ? m_memory.restoredOrigin(usable)
        : std::nullopt;
    std::optional<FloatingPoint> pointer;
    if (placement == NewFloatingPlacement::Cursor) {
      pointer = placementPointer(*m_view.ownWorkspace(), *output);
      if (!pointer) {
        placement = NewFloatingPlacement::Center;
      }
    }
    const bool useFramePlacement = stacking || placement != NewFloatingPlacement::Center;
    const int border = m_view.chrome().borderInset();
    const int bar = m_view.chrome().titleBarHeight();
    // The normal margin includes the configured border. Place complete frames using only the gap.
    wlr_box bounds = usable;
    if (placement != NewFloatingPlacement::Center) {
      const auto& layout = m_view.ownWorkspace()->layoutConfig();
      const wlr_box inset = insetFloatingArea(usable, layout.struts, layout.gap);
      // Negative struts can extend past the output.
      if (!wlr_box_intersection(&bounds, &inset, &usable)) {
        bounds = usable;
      }
    }
    const bool automatic = !placementSize
        && !position
        && m_view.attachment().transientParent() == nullptr
        && useFramePlacement
        && !m_view.rules().opening().rules.defaultFloatingWidth
        && !m_view.rules().opening().rules.defaultFloatingWidthPx
        && !m_view.rules().opening().rules.defaultFloatingHeight
        && !m_view.rules().opening().rules.defaultFloatingHeightPx
        && !m_view.role().scheduledFullscreen()
        && !m_view.role().scheduledMaximized();
    if (automatic) {
      const auto [width, height] = m_view.floatingSize().current();
      const wlr_box area = placement == NewFloatingPlacement::Center
          ? marginArea(usable)
          : wlr_box{
                bounds.x + border, bounds.y + border, std::max(1, bounds.width - 2 * border),
                std::max(1, bounds.height - 2 * border)
            };
      const int availableHeight = std::max(1, area.height - bar);
      if (width > 0 && height > 0 && (width > area.width || height > availableHeight)) {
        const double scale =
            std::min(static_cast<double>(area.width) / width, static_cast<double>(availableHeight) / height);
        const SizeHints hints = m_view.role().sizeHints();
        placementSize = std::array{
            clampWidth(static_cast<int>(width * scale), hints), clampHeight(static_cast<int>(height * scale), hints)
        };
        m_view.floatingSize().request((*placementSize)[0], (*placementSize)[1]);
      }
    }
    std::optional<FloatingPoint> origin = anchoredPosition(usable, position, placementSize);
    if (!origin) {
      return;
    }
    if (position) {
      m_memory.rememberPositionFraction(*origin, usable);
#if UMBRIEL_HAS_XWAYLAND
    } else if (m_view.role().passiveUtility()) {
      m_view.role().xwayland()->placeAtClientPosition();
      return;
#endif
    } else if (const View* parent = m_view.attachment().transientParent()) {
      // Where the parent is headed, not where its node is mid-animation right after it mapped. A fullscreen parent
      // shows over any panel, so the whole output counts as visible for it.
      const wlr_box shownIn = parent->role().scheduledFullscreen() ? parent->fullscreen().area() : usable;
      const wlr_box& geo = m_view.role().geometry();
      const auto size = placementSize.value_or(
          std::array{geo.width > 0 ? geo.width : usable.width, geo.height > 0 ? geo.height : usable.height}
      );
      origin = centeredOverShown(parent->placement().targetBox(), shownIn, size[0], size[1]);
    } else if (useFramePlacement) {
      const auto [width, height] = placementSize.value_or(m_view.floatingSize().current());
      const int frameWidth = width + 2 * border;
      const int frameHeight = height + bar + 2 * border;
      if (width <= 0 || height <= 0 || frameWidth > bounds.width || frameHeight > bounds.height) {
        placement = NewFloatingPlacement::Center;
      }
      FloatingPoint frame{origin->x - border, origin->y - bar - border};
      const int maxX = bounds.x + bounds.width - frameWidth;
      const int maxY = bounds.y + bounds.height - frameHeight;
      if (placement != NewFloatingPlacement::Center && (restored || pointer)) {
        const int x = restored ? restored->x - border : pointer->x - frameWidth / 2;
        const int y = restored ? restored->y - bar - border : pointer->y - frameHeight / 2;
        frame = {std::clamp(x, bounds.x, maxX), std::clamp(y, bounds.y, maxY)};
      } else if (placement == NewFloatingPlacement::Random) {
        static std::mt19937 random{std::random_device{}()};
        frame = {
            std::uniform_int_distribution<int>(bounds.x, maxX)(random),
            std::uniform_int_distribution<int>(bounds.y, maxY)(random)
        };
      } else {
        int step = floatingCascadeStep(bar, border);
        std::vector<wlr_box> taken;
        const auto& stack = m_view.ownWorkspace()->floating().order();
        for (const View* other : std::views::reverse(stack)) {
          if (other != &m_view
              && other->mapped()
              && other->placement().floating()
              && other->motion().positioned()
              && (placement == NewFloatingPlacement::Remaining ? !other->minimize().minimized()
                                                               : !other->placement().pinned())
              && !other->role().scheduledFullscreen()) {
            const int otherBorder = other->chrome().borderInset();
            const int otherBar = other->chrome().titleBarHeight();
            const auto [otherWidth, otherHeight] = other->floatingSize().current();
            taken.push_back({
                .x = other->motion().targetX() - otherBorder,
                .y = other->motion().targetY() - otherBar - otherBorder,
                .width = otherWidth + 2 * otherBorder,
                .height = otherHeight + otherBar + 2 * otherBorder,
            });
            step = std::max(step, floatingCascadeStep(otherBar, otherBorder));
          }
        }
        frame = placement == NewFloatingPlacement::Remaining
            ? remainingOrigin(bounds, frameWidth, frameHeight, taken, output->layoutBox())
            : cascadeOrigin(frame, taken, step, usable, frameWidth, frameHeight);
      }
      origin = {.x = frame.x + border, .y = frame.y + bar + border};
    }
    *origin = keepTitleBarReachable(*origin, m_view.chrome().titleBarHeight(), usable);
    if (placement != NewFloatingPlacement::Center) {
      m_memory.rememberPositionFraction(*origin, usable);
    }
    m_view.motion().setPosition(origin->x, origin->y);
  }

  std::optional<std::array<int, 2>> FloatingGeometry::axisBasis(bool width) const {
    if (!m_view.mapped() || m_view.placement().tiled()) {
      return std::nullopt;
    }
    const wlr_box usable = usableArea();
    const auto [basisWidth, basisHeight] = m_view.floatingSize().current();
    const int basis = width ? basisWidth : basisHeight;
    const int extent = width ? usable.width : usable.height;
    if (extent <= 0 || basis <= 0) {
      return std::nullopt;
    }
    return std::array{basis, extent};
  }

  std::optional<double> FloatingGeometry::fraction(bool width) const {
    const auto axis = axisBasis(width);
    if (!axis) {
      return std::nullopt;
    }
    return floatingSizeFraction((*axis)[0], (*axis)[1]);
  }

  double FloatingGeometry::fullFraction(bool width) const {
    const wlr_box usable = usableArea();
    const wlr_box full = fullBox(usable);
    return width ? floatingSizeFraction(full.width, usable.width) : floatingSizeFraction(full.height, usable.height);
  }

  bool FloatingGeometry::resizeFractions(
      const std::optional<double>& widthFraction, const std::optional<double>& heightFraction, bool animate
  ) {
    if (!m_view.mapped()
        || m_view.placement().tiled()
        || m_view.role().currentFullscreen()
        || m_view.role().scheduledFullscreen()) {
      return false;
    }
    const wlr_box usable = usableArea();
    if (usable.width <= 0 || usable.height <= 0) {
      return false;
    }
    const SizeHints hints = m_view.role().sizeHints();
    const wlr_box start = resizeBox(usable);
    const wlr_box full = fullBox(usable);
    const int width = widthFraction
        ? clampWidth(floatingFractionSize(*widthFraction, usable.width, usable.width - full.width), hints)
        : start.width;
    const int height = heightFraction
        ? clampHeight(floatingFractionSize(*heightFraction, usable.height, usable.height - full.height), hints)
        : start.height;
    if (width <= 0 || height <= 0) {
      return false;
    }
    m_view.region().forget();
    m_view.maximize().dropForResize();
    m_view.floatingSize().request(width, height);
    if (animate) {
      m_view.presentation().beginResizeAnimation(width, height);
    } else {
      m_view.presentation().cancelSizeAnimation();
      m_view.floatingSize().settleAsPointer();
    }
    if (start.x != m_view.motion().targetX() || start.y != m_view.motion().targetY()) {
      m_view.motion().animateTo(start.x, start.y);
    }
    clampPositionForSize(width, height);
    return true;
  }

  void FloatingGeometry::resizeEdge(uint32_t edges, double delta) {
    // Mirror the guard set of resizeFloatingFractions: a fullscreen view owns its
    // size, a tiled one has no floating box, and a view with no usable area has
    // nothing to size against.
    if (!m_view.mapped()
        || m_view.placement().tiled()
        || m_view.role().currentFullscreen()
        || m_view.role().scheduledFullscreen()) {
      return;
    }
    const wlr_box usable = usableArea();
    if (usable.width <= 0 || usable.height <= 0) {
      return;
    }
    const bool widthAxis = (edges & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT)) != 0;
    const auto current = fraction(widthAxis);
    if (!current) {
      return;
    }
    // The same step rule as the fraction path: a 0.1 floor so a hint-less client cannot collapse to a single pixel,
    // and a float already past a limit never moves against the step.
    const auto target = stepFraction(*current, delta, fullFraction(widthAxis));
    if (!target) {
      return;
    }
    // The action's anchor would replace the one a center drag still resizes around.
    m_view.cancelCenterResize();
    const SizeHints hints = m_view.role().sizeHints();
    // A pending size and the position animation target form one logical box.
    // Anchor that box rather than the in-flight scene node, so repeated actions
    // keep the same far edge while the previous resize is still animating.
    const wlr_box anchor = resizeBox(usable);
    const wlr_box full = fullBox(usable);
    const int width = widthAxis
        ? clampWidth(floatingFractionSize(*target, usable.width, usable.width - full.width), hints)
        : anchor.width;
    const int height = widthAxis
        ? anchor.height
        : clampHeight(floatingFractionSize(*target, usable.height, usable.height - full.height), hints);
    if (width <= 0 || height <= 0) {
      return;
    }
    // Pin the edge opposite the named one, then take the same steps as the fraction path: drop a maximize, animate the
    // change, keep the window on screen. The origin animates with the size (same duration and curve), so the opposite
    // edge stays put while the client catches up.
    //
    // The anchor session stays open until the client answers the configure, so a commit at a different size still
    // recomputes the origin from the actual geometry. finishFloatingResize ends the session but keeps the anchor until
    // the request settles; that commit re-pins the edge and retires the anchor.
    const FloatingPoint anchoredOrigin =
        anchoredContentOrigin(anchor, edges, {.x = 0, .y = 0, .width = width, .height = height});
    m_view.floatingSize().anchorResize(anchor, edges);
    m_view.region().forget();
    m_view.maximize().dropForResize();
    m_view.floatingSize().request(width, height);
    m_view.presentation().beginResizeAnimation(width, height);
    m_view.motion().animateTo(anchoredOrigin.x, anchoredOrigin.y);
    clampPositionForSize(width, height);
    m_view.floatingSize().finishResize();
  }

  void FloatingGeometry::placeMaximized(const wlr_box& box, bool animate) {
    if (box.width <= 0 || box.height <= 0) {
      return;
    }
    m_maximizedBox = box;
    m_view.floatingSize().request(box.width, box.height);
    if (animate) {
      m_view.presentation().beginResizeAnimation(box.width, box.height);
      m_view.motion().animateTo(box.x, box.y);
    } else {
      m_view.motion().setPosition(box.x, box.y);
    }
  }

  void FloatingGeometry::refitMaximized() {
    // A scratchpad window has no workspace: its manager refits it with the box this view computes.
    if (m_view.placement().tiled()
        || !m_view.mapped()
        || !m_view.maximize().floatingMaximized()
        || m_view.ownWorkspace() == nullptr
        || m_view.role().scheduledFullscreen()) {
      return;
    }
    if (m_hold.moves(&m_view)) {
      return;
    }
    const wlr_box box = maximizedBox(usableArea());
    const bool moved = box.x != m_maximizedBox.x
        || box.y != m_maximizedBox.y
        || box.width != m_maximizedBox.width
        || box.height != m_maximizedBox.height;
    if (moved) {
      m_view.drag().resetResizePhysics();
      placeMaximized(box, false);
      m_view.floatingSize().syncSurfaceClip();
    }
  }

} // namespace umbriel
