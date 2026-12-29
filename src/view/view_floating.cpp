#include "config/config.h"
#include "input/cursor.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "layout/layout.h"
#include "layout/scrolling.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/effect_registry.h"
#include "scene/surface_blur.h"
#include "server/server.h"
#include "view/view.h"
extern "C" {
#include <umbrielfx/render/effect.h>
}
#include "view/size_hints.h"
#include "view/view_internal.h"
// clang-format off
#include <algorithm>
#include <random>
#include <ranges>
#include "wlr.h"
// clang-format on
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "xwayland/xwayland.h"

namespace umbriel {
  std::array<int, 2> View::floatingRuleSize(const ResolvedWindowRule& rule, const wlr_box& usable) const {
    const SizeHints hints = sizeHints();
    const int border = rule.borderWidth.value_or(config().appearance.borderWidth)
        + rule.outerBorderWidth.value_or(config().appearance.outerBorderWidth);
    const int bar = wantsTitleBar(rule.titleBar.value_or(config().appearance.titleBar.mode))
        ? rule.titleBarHeight.value_or(config().appearance.titleBar.height)
        : 0;
    int width = 0;
    int height = 0;
    if (rule.defaultFloatingWidthPx) {
      width = clampWidth(*rule.defaultFloatingWidthPx, hints);
    } else if (rule.defaultFloatingWidth && usable.width > 0) {
      width = clampWidth(floatingFractionSize(*rule.defaultFloatingWidth, usable.width, 2 * border), hints);
    }
    if (rule.defaultFloatingHeightPx) {
      height = clampHeight(*rule.defaultFloatingHeightPx, hints);
    } else if (rule.defaultFloatingHeight && usable.height > 0) {
      height = clampHeight(floatingFractionSize(*rule.defaultFloatingHeight, usable.height, 2 * border + bar), hints);
    }
    return {width, height};
  }

  wlr_box View::floatingUsableArea() const {
    if (m_workspace != nullptr && m_workspace->group() != nullptr && m_workspace->group()->output() != nullptr) {
      return m_workspace->group()->output()->usableArea();
    }
    if (m_server != nullptr && m_server->scratchpadManager() != nullptr) {
      if (Output* output = m_server->scratchpadManager()->outputFor(this)) {
        return output->usableArea();
      }
    }
    return m_server->usableAreaAt(layoutX(), layoutY());
  }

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

    std::optional<FloatingPoint> placementPointer(Server& server, const Workspace& workspace, const Output& output) {
      const auto* pointer = server.cursor() != nullptr ? server.cursor()->wlr() : nullptr;
      if (!workspace.active()
          || pointer == nullptr
          || output.hasFullscreenView()
          || (server.overview() != nullptr && server.overview()->active())
          || wlr_output_layout_output_at(server.outputLayout(), pointer->x, pointer->y) != output.wlr()) {
        return std::nullopt;
      }
      wlr_surface* surface = nullptr;
      LayerSurface* layer = nullptr;
      double sx = 0;
      double sy = 0;
      server.focus().viewAt(pointer->x, pointer->y, &surface, &sx, &sy, &layer);
      if (layer != nullptr) {
        return std::nullopt;
      }
      return FloatingPoint{static_cast<int>(std::floor(pointer->x)), static_cast<int>(std::floor(pointer->y))};
    }
  } // namespace

  wlr_box View::floatingMarginArea(const wlr_box& usable, const ResolvedLayoutConfig* layout) const {
    if (layout == nullptr && m_workspace != nullptr) {
      layout = &m_workspace->layoutConfig();
    }
    const LayoutStruts& struts = layout != nullptr ? layout->struts : config().layout.struts;
    const int pad = layout != nullptr ? layout->edgePad : config().layoutEdgePad();
    return insetFloatingArea(usable, struts, pad);
  }

  wlr_box View::floatingMaximizedBox(const wlr_box& usable, const ResolvedLayoutConfig* layout) const {
    return floatingMaximizedBox(usable, m_maximizedToEdges, titleBarHeight(), layout);
  }

  wlr_box View::floatingMaximizedBox(
      const wlr_box& usable, bool maximizedToEdges, int barHeight, const ResolvedLayoutConfig* layout
  ) const {
    if (usable.width <= 0 || usable.height <= 0) {
      return usable;
    }
    const wlr_box area = contentBoxInTile(maximizedToEdges ? usable : floatingMarginArea(usable, layout), barHeight);
    // A client whose maximum size is below the area (a fixed-size splash) keeps that size, centered in the area
    // rather than pinned to its corner.
    const SizeHints hints = sizeHints();
    const int width = std::min(area.width, clampWidth(area.width, hints));
    const int height = std::min(area.height, clampHeight(area.height, hints));
    return {
        .x = area.x + ((area.width - width) / 2),
        .y = area.y + ((area.height - height) / 2),
        .width = width,
        .height = height,
    };
  }

  wlr_box View::floatingFullBox(const wlr_box& usable) const {
    return contentBoxInTile(floatingMarginArea(usable), titleBarHeight());
  }

  wlr_box View::floatingResizeBox(const wlr_box& usable) const {
    if (m_maximizedToEdges) {
      return floatingMaximizedBox(usable, false, titleBarHeight(), nullptr);
    }
    const auto [width, height] = floatingSize();
    return {.x = layoutTargetX(), .y = layoutTargetY(), .width = width, .height = height};
  }

  wlr_box View::openingUsableArea(Output* targetOutput) const {
    const wlr_cursor* cursor = m_server->cursor()->wlr();
    if (targetOutput == nullptr) {
      return m_server->usableAreaAt(cursor->x, cursor->y);
    }
    wlr_box usable = targetOutput->usableArea();
    if (usable.width <= 0 || usable.height <= 0) {
      wlr_output_layout_get_box(m_server->outputLayout(), targetOutput->wlr(), &usable);
    }
    if (usable.width <= 0 || usable.height <= 0) {
      usable = m_server->usableAreaAt(cursor->x, cursor->y);
    }
    return usable;
  }

  FloatingPoint View::grabbableOrigin(FloatingPoint origin, const wlr_box& usable) const {
    return keepTitleBarReachable(clampFloatingOrigin(origin, geometryBox(), usable), titleBarHeight(), usable);
  }

  FloatingPoint View::settleFloatingDrop(int x, int y) {
    if (m_floating.anchor()) {
      clearFloatingSizeRequest();
    }
    const wlr_box usable = floatingUsableArea();
    const FloatingPoint settled = grabbableOrigin({x, y}, usable);
    if (settled.x != x || settled.y != y) {
      animateTo(settled.x, settled.y);
    } else {
      setPosition(x, y);
    }
    rememberFloatingPosition();
    return settled;
  }

  std::optional<FloatingPoint> View::floatingClampTarget(FloatingPoint origin, int width, int height, bool resize) {
    if (m_tiled || !m_mapped || attached() || scheduledFullscreen() || scheduledMaximized() || sizeGrabActive()) {
      return std::nullopt;
    }
    if (Cursor* cursor = m_server->cursor(); cursor != nullptr && cursor->isDraggingView(this)) {
      return std::nullopt;
    }
    const wlr_box usable = floatingUsableArea();
    if (usable.width <= 0 || usable.height <= 0 || width <= 0 || height <= 0) {
      return std::nullopt;
    }
    const wlr_box& geo = geometryBox();
    const wlr_box box{.x = geo.x, .y = geo.y, .width = width, .height = height};
    const FloatingPoint clamped = keepTitleBarReachable(
        resize ? clampFloatingOriginForResize(origin, box, usable, floatingFullBox(usable))
               : clampFloatingOrigin(origin, box, usable),
        titleBarHeight(), usable
    );
    if (clamped.x == origin.x && clamped.y == origin.y) {
      return std::nullopt;
    }
    return clamped;
  }

  void View::clampFloatingPosition() {
    // Mid-tween the clamp applies to where the tween is headed and retargets it. Skipping instead would spend the
    // usable-change check on a target that settles out of the margin, and the change is never re-checked.
    const bool animating = m_posX.animating() || m_posY.animating();
    const wlr_box& geo = geometryBox();
    const FloatingPoint origin{
        .x = animating ? layoutTargetX() : layoutX(),
        .y = animating ? layoutTargetY() : layoutY(),
    };
    if (const auto clamped = floatingClampTarget(origin, geo.width, geo.height, false)) {
      if (animating) {
        animateTo(clamped->x, clamped->y);
      } else {
        setPosition(clamped->x, clamped->y);
      }
    }
  }

  void View::clampFloatingPositionForSize(int width, int height) {
    const FloatingPoint origin{.x = layoutTargetX(), .y = layoutTargetY()};
    if (const auto clamped = floatingClampTarget(origin, width, height, true)) {
      animateTo(clamped->x, clamped->y);
    }
  }

  void View::rememberFloatingPosition() {
    if (m_tiled) {
      return;
    }
    m_floating.rememberPositionFraction({layoutTargetX(), layoutTargetY()}, floatingUsableArea());
  }

  void View::restoreFloatingPosition(bool rememberRestored) {
    if (m_tiled) {
      return;
    }
    const wlr_box usable = floatingUsableArea();
    if (const std::optional<FloatingPoint> restored = m_floating.restoredOrigin(usable)) {
      // The remembered fraction is proportional, so on a smaller output it can resolve outside the grabbable margin
      // (a scale jump can leave the window fully off). Placements land inside it, and the clamped origin (where the
      // window actually is) is what gets re-anchored.
      const FloatingPoint origin = grabbableOrigin(*restored, usable);
      animateTo(origin.x, origin.y);
      if (rememberRestored) {
        // Re-anchor on the new usable area so a second deliberate cross-output move lands proportionally again.
        m_floating.rememberPositionFraction(origin, usable);
      }
      return;
    }
    clampFloatingPosition();
  }

  bool View::centerFloating() {
    if (!m_mapped || m_tiled || scheduledFullscreen() || currentFullscreen()) {
      return false;
    }
    const wlr_box usable = floatingUsableArea();
    const wlr_box& geo = geometryBox();
    if (usable.width <= 0 || usable.height <= 0 || geo.width <= 0 || geo.height <= 0) {
      return false;
    }
    FloatingPoint origin = centeredOrigin(usable, geo.width, geo.height + titleBarHeight());
    origin.y += titleBarHeight();
    clearFloatingSizeRequest();
    clearRegionState();
    animateTo(origin.x, origin.y);
    m_floating.rememberPositionFraction(origin, usable);
    return true;
  }

  bool View::moveFloatingTo(const WindowPosition& position) {
    if (!m_mapped || m_tiled || scheduledFullscreen() || currentFullscreen()) {
      return false;
    }

    const wlr_box usable = floatingUsableArea();

    const auto floatingPosition = getFloatingPosition(usable, position, std::nullopt);
    if (!floatingPosition) {
      return false;
    }
    clearFloatingSizeRequest();
    clearRegionState();
    animateTo(floatingPosition->x, floatingPosition->y);
    m_floating.rememberPositionFraction(*floatingPosition, usable);
    return true;
  }

  bool View::moveFloatingBy(int deltaX, int deltaY) {
    if (!m_mapped || m_tiled || scheduledFullscreen() || currentFullscreen()) {
      return false;
    }
    const wlr_box& geo = geometryBox();
    const wlr_box usable = floatingUsableArea();
    if (usable.width <= 0 || usable.height <= 0 || geo.width <= 0 || geo.height <= 0) {
      return false;
    }
    FloatingPoint origin = {.x = layoutTargetX() + deltaX, .y = layoutTargetY() + deltaY};
    origin = clampFloatingOrigin(origin, geo, usable);
    clearFloatingSizeRequest();
    clearRegionState();
    animateTo(origin.x, origin.y);
    m_floating.rememberPositionFraction(origin, usable);
    return true;
  }

  bool View::moveFloatingToEdge(wlr_edges edge) {
    if (!m_mapped || m_tiled || scheduledFullscreen() || currentFullscreen()) {
      return false;
    }
    const wlr_box& geo = geometryBox();
    const wlr_box usable = floatingUsableArea();
    if (usable.width <= 0 || usable.height <= 0 || geo.width <= 0 || geo.height <= 0) {
      return false;
    }
    const wlr_box area = floatingMarginArea(usable);
    const FloatingPoint current{.x = layoutTargetX(), .y = layoutTargetY()};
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
      origin.y = area.y + titleBarHeight();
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
    clearFloatingSizeRequest();
    clearRegionState();
    animateTo(origin.x, origin.y);
    m_floating.rememberPositionFraction(origin, usable);
    return true;
  }

  std::optional<FloatingPoint> View::getFloatingPosition(
      const wlr_box usable, const std::optional<WindowPosition>& position, const std::optional<std::array<int, 2>> size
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
      const wlr_box& geo = geometryBox();
      w = geo.width > 0 ? geo.width : usable.width;
      h = geo.height > 0 ? geo.height : usable.height;
    }
    // Floats keep their own size; only center within the usable area.
    const int width = w;
    const int height = h;
    FloatingPoint origin = centeredOrigin(usable, width, height + titleBarHeight());
    origin.y += titleBarHeight();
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
    return keepTitleBarReachable(origin, titleBarHeight(), usable);
  }

  void View::placeInUsableArea(
      const std::optional<WindowPosition>& position, std::optional<std::array<int, 2>> placementSize,
      std::optional<NewFloatingPlacement> policy
  ) {
    if (attached()) {
      return;
    }
    const wlr_box usable = floatingUsableArea();

    const bool stacking = m_workspace != nullptr && m_workspace->layoutMode() == LayoutMode::Stacking;
    Output* output =
        m_workspace != nullptr && m_workspace->group() != nullptr ? m_workspace->group()->output() : nullptr;
    if (output == nullptr
        || position
        || transientParent() != nullptr
        || passiveXwaylandUtility()
        || scheduledFullscreen()
        || scheduledMaximized()) {
      policy.reset();
    }
    NewFloatingPlacement placement = policy.value_or(NewFloatingPlacement::Center);
    const auto restored = placement == NewFloatingPlacement::Random || placement == NewFloatingPlacement::Remaining
        ? m_floating.restoredOrigin(usable)
        : std::nullopt;
    std::optional<FloatingPoint> pointer;
    if (placement == NewFloatingPlacement::Cursor) {
      pointer = placementPointer(*m_server, *m_workspace, *output);
      if (!pointer) {
        placement = NewFloatingPlacement::Center;
      }
    }
    const bool useFramePlacement = stacking || placement != NewFloatingPlacement::Center;
    const int border = borderInset();
    const int bar = titleBarHeight();
    // The normal margin includes the configured border. Place complete frames using only the gap.
    wlr_box bounds = usable;
    if (placement != NewFloatingPlacement::Center) {
      const auto& layout = m_workspace->layoutConfig();
      const wlr_box inset = insetFloatingArea(usable, layout.struts, layout.gap);
      // Negative struts can extend past the output.
      if (!wlr_box_intersection(&bounds, &inset, &usable)) {
        bounds = usable;
      }
    }
    const bool automatic = !placementSize
        && !position
        && transientParent() == nullptr
        && useFramePlacement
        && !m_initialRules.defaultFloatingWidth
        && !m_initialRules.defaultFloatingWidthPx
        && !m_initialRules.defaultFloatingHeight
        && !m_initialRules.defaultFloatingHeightPx
        && !scheduledFullscreen()
        && !scheduledMaximized();
    if (automatic) {
      const auto [width, height] = floatingSize();
      const wlr_box area = placement == NewFloatingPlacement::Center
          ? floatingMarginArea(usable)
          : wlr_box{
                bounds.x + border, bounds.y + border, std::max(1, bounds.width - 2 * border),
                std::max(1, bounds.height - 2 * border)
            };
      const int availableHeight = std::max(1, area.height - bar);
      if (width > 0 && height > 0 && (width > area.width || height > availableHeight)) {
        const double scale =
            std::min(static_cast<double>(area.width) / width, static_cast<double>(availableHeight) / height);
        const SizeHints hints = sizeHints();
        placementSize = std::array{
            clampWidth(static_cast<int>(width * scale), hints), clampHeight(static_cast<int>(height * scale), hints)
        };
        requestFloatingSize((*placementSize)[0], (*placementSize)[1]);
      }
    }
    std::optional<FloatingPoint> origin = getFloatingPosition(usable, position, placementSize);
    if (!origin) {
      return;
    }
    if (position) {
      m_floating.rememberPositionFraction(*origin, usable);
    } else if (passiveXwaylandUtility()) {
      const XwaylandRegion region = m_server->xwayland()->outputs().regionAtX(m_xsurface->x, m_xsurface->y);
      setPosition(region.toLayoutX(m_xsurface->x), region.toLayoutY(m_xsurface->y));
      return;
    } else if (const View* parent = transientParent()) {
      // Where the parent is headed, not where its node is mid-animation right after it mapped. A fullscreen parent
      // shows over any panel, so the whole output counts as visible for it.
      const wlr_box shownIn = parent->scheduledFullscreen() ? parent->fullscreenArea() : usable;
      const wlr_box& geo = geometryBox();
      const auto size = placementSize.value_or(
          std::array{geo.width > 0 ? geo.width : usable.width, geo.height > 0 ? geo.height : usable.height}
      );
      origin = centeredOverShown(parent->targetBox(), shownIn, size[0], size[1]);
    } else if (useFramePlacement) {
      const auto [width, height] = placementSize.value_or(floatingSize());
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
        const auto& stack = m_workspace->floatingStack();
        for (const View* other : std::views::reverse(stack)) {
          if (other != this
              && other->mapped()
              && other->floating()
              && other->positioned()
              && (placement == NewFloatingPlacement::Remaining ? !other->minimized() : !other->pinned())
              && !other->scheduledFullscreen()) {
            const int otherBorder = other->borderInset();
            const int otherBar = other->titleBarHeight();
            const auto [otherWidth, otherHeight] = other->floatingSize();
            taken.push_back({
                .x = other->layoutTargetX() - otherBorder,
                .y = other->layoutTargetY() - otherBar - otherBorder,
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
    *origin = keepTitleBarReachable(*origin, titleBarHeight(), usable);
    if (placement != NewFloatingPlacement::Center) {
      m_floating.rememberPositionFraction(*origin, usable);
    }
    setPosition(origin->x, origin->y);
  }

  void View::requestFloatingSize(int width, int height) {
    if (m_floating.pendingSize() == std::optional{std::array{width, height}}) {
      return;
    }
    clearPointerResizeSettling();
    m_floating.setPendingSize(width, height);

    // Replace queued pointer targets without flooding a client retaining its buffer.
    if (m_floatingSizeConfigure && m_floatingSizeConfigure->throttled) {
      return;
    }
    sendFloatingSize(width, height);
  }

  void View::sendFloatingSize(int width, int height) {
    const wlr_box content = committedContentBox();
    const wlr_surface* surface = rootSurface();
    const Cursor* cursor = m_server->cursor();
    const bool pointerResize = !m_tiled && cursor != nullptr && cursor->isResizingView(this);
    m_xwaylandResizeConfigurePending = pointerResize && m_xsurface != nullptr;
    const uint32_t serial = configureSize(width, height);
    m_floating.recordSizeRequest(width, height, serial);
    m_floatingSizeConfigure = FloatingSizeConfigure{
        .size = {width, height},
        .base = {content.width, content.height},
        .serial = serial,
        .surfaceSeq = surface != nullptr ? surface->current.seq : 0,
        .supplied = false,
        .throttled = pointerResize && (width != content.width || height != content.height),
    };
  }

  void View::commitFloatingSize() {
    if (!m_floatingSizeConfigure || !configureSettled(m_floatingSizeConfigure->serial)) {
      return;
    }
    FloatingSizeConfigure& sent = *m_floatingSizeConfigure;
    const wlr_surface* surface = rootSurface();
    if (m_toplevel != nullptr
        && surface != nullptr
        && surface->current.seq != sent.surfaceSeq
        && (surface->current.committed & WLR_SURFACE_STATE_BUFFER) != 0
        && surface->buffer != nullptr) {
      // A same-sized buffer answers a constrained resize only after an acknowledged configure serial. Xwayland can
      // still commit buffers at the old size while its new X pixmap is being created.
      sent.supplied = true;
    }
    const wlr_box content = committedContentBox();
    if (!sent.throttled || !floatingSizeResponseUsable({content.width, content.height}, sent.base, sent.supplied)) {
      return;
    }
    sent.throttled = false;
    if (const auto pending = m_floating.pendingSize(); pending && *pending != sent.size) {
      sendFloatingSize((*pending)[0], (*pending)[1]);
    } else if (m_xsurface != nullptr) {
      syncXwaylandConfigure();
    }
  }

  void View::clearFloatingSizeRequest() {
    m_floating.clearSizeRequest();
    m_floatingSizeConfigure.reset();
    m_xwaylandResizeConfigurePending = false;
    clearPointerResizeSettling();
  }

  std::array<int, 2> View::floatingSize() const {
    if (const auto& pending = m_floating.pendingSize()) {
      return *pending;
    }
    const wlr_box& geo = geometryBox();
    return {geo.width, geo.height};
  }

  std::optional<std::array<int, 2>> View::floatingAxisBasis(bool width) const {
    if (!m_mapped || m_tiled) {
      return std::nullopt;
    }
    const wlr_box usable = floatingUsableArea();
    const auto [basisWidth, basisHeight] = floatingSize();
    const int basis = width ? basisWidth : basisHeight;
    const int extent = width ? usable.width : usable.height;
    if (extent <= 0 || basis <= 0) {
      return std::nullopt;
    }
    return std::array{basis, extent};
  }

  std::optional<double> View::floatingFraction(bool width) const {
    const auto axis = floatingAxisBasis(width);
    if (!axis) {
      return std::nullopt;
    }
    return floatingSizeFraction((*axis)[0], (*axis)[1]);
  }

  double View::fullFloatingFraction(bool width) const {
    const wlr_box usable = floatingUsableArea();
    const wlr_box full = floatingFullBox(usable);
    return width ? floatingSizeFraction(full.width, usable.width) : floatingSizeFraction(full.height, usable.height);
  }

  bool View::resizeFloatingFractions(
      const std::optional<double>& widthFraction, const std::optional<double>& heightFraction, bool animate
  ) {
    if (!m_mapped || m_tiled || currentFullscreen() || scheduledFullscreen()) {
      return false;
    }
    const wlr_box usable = floatingUsableArea();
    if (usable.width <= 0 || usable.height <= 0) {
      return false;
    }
    const SizeHints hints = sizeHints();
    const wlr_box start = floatingResizeBox(usable);
    const wlr_box full = floatingFullBox(usable);
    const int width = widthFraction
        ? clampWidth(floatingFractionSize(*widthFraction, usable.width, usable.width - full.width), hints)
        : start.width;
    const int height = heightFraction
        ? clampHeight(floatingFractionSize(*heightFraction, usable.height, usable.height - full.height), hints)
        : start.height;
    if (width <= 0 || height <= 0) {
      return false;
    }
    clearRegionState();
    dropMaximizedForResize();
    requestFloatingSize(width, height);
    if (animate) {
      beginResizeAnimation(width, height);
    } else {
      cancelSizeAnimation();
      m_pointerResizeSettling = m_floatingSizeConfigure.has_value();
    }
    if (start.x != layoutTargetX() || start.y != layoutTargetY()) {
      animateTo(start.x, start.y);
    }
    clampFloatingPositionForSize(width, height);
    return true;
  }

  std::array<int, 2> View::floatingRestoreSize() const {
    if (m_floating.size()) {
      return *m_floating.size();
    }
    // First-time floats prefer the last acked or scheduled configure size,
    // then fall back to the layout target and committed geometry.
    int width = currentSize().width;
    int height = currentSize().height;
    if (width <= 0 || height <= 0) {
      width = scheduledSize().width;
      height = scheduledSize().height;
    }
    if ((width <= 0 || height <= 0) && m_workspace != nullptr) {
      const wlr_box target = m_workspace->layout().targetBox(this);
      if (target.width > 0 && target.height > 0) {
        const SizeHints hints = sizeHints();
        width = clampWidth(target.width, hints);
        height = clampHeight(target.height, hints);
      }
    }
    if (width <= 0 || height <= 0) {
      const wlr_box& geo = geometryBox();
      width = geo.width;
      height = geo.height;
    }
    return {width, height};
  }

  void View::beginFloatingResize(uint32_t edges) {
    releaseOpeningPresentation(false, true);
    clearRegionState(true);
    cancelPositionAnimation();
    // The grab shows the client's frame as drawn, so a size animation in flight ends at the committed size.
    const wlr_box content = committedContentBox();
    m_presentation.setRegion(content.width, content.height);
    const wlr_box box{layoutX(), layoutY(), content.width, content.height};
    m_floating.beginResize(box, edges);
    resizeFloating(box.width, box.height);
    syncOwnedPresentation();
  }

  void View::resizeFloating(int width, int height) {
    // Only the request follows the pointer: the frame, position included, follows the client's commits.
    m_deferXwaylandConfigure = true;
    requestFloatingSize(width, height);
    m_deferXwaylandConfigure = false;
    if (m_xsurface != nullptr) {
      syncXwaylandConfigure();
    }
  }

  void View::clearPointerResizeSettling() {
    if (!m_pointerResizeSettling) {
      return;
    }
    m_pointerResizeSettling = false;
    if (!sizeGrabTracksPointer() && m_dragResizeAxes.active()) {
      m_dragPhysics.release();
      m_dragResizeAxes = {};
    }
  }

  void View::resetResizePhysics() {
    if (m_dragPhysicsMode == DragPhysicsMode::Resize) {
      resetDragPhysics();
    }
  }

  void View::resizeFloatingEdge(uint32_t edges, double delta) {
    // Mirror the guard set of resizeFloatingFractions: a fullscreen view owns its
    // size, a tiled one has no floating box, and a view with no usable area has
    // nothing to size against.
    if (!m_mapped || m_tiled || currentFullscreen() || scheduledFullscreen()) {
      return;
    }
    const wlr_box usable = floatingUsableArea();
    if (usable.width <= 0 || usable.height <= 0) {
      return;
    }
    const bool widthAxis = (edges & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT)) != 0;
    const auto current = floatingFraction(widthAxis);
    if (!current) {
      return;
    }
    // The same step rule as the fraction path: a 0.1 floor so a hint-less client cannot collapse to a single pixel,
    // and a float already past a limit never moves against the step.
    const auto target = stepFraction(*current, delta, fullFloatingFraction(widthAxis));
    if (!target) {
      return;
    }
    const SizeHints hints = sizeHints();
    // A pending size and the position animation target form one logical box.
    // Anchor that box rather than the in-flight scene node, so repeated actions
    // keep the same far edge while the previous resize is still animating.
    const wlr_box anchor = floatingResizeBox(usable);
    const wlr_box full = floatingFullBox(usable);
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
    clearRegionState();
    m_floating.beginResize(anchor, edges);
    dropMaximizedForResize();
    requestFloatingSize(width, height);
    beginResizeAnimation(width, height);
    animateTo(anchoredOrigin.x, anchoredOrigin.y);
    clampFloatingPositionForSize(width, height);
    finishFloatingResize();
  }

  void View::finishFloatingResize() {
    const bool pointerResize = sizeGrabTracksPointer();
    m_floating.endResize();
    const auto pending = m_floating.pendingSize();
    const bool queued = m_floatingSizeConfigure
        && m_floatingSizeConfigure->throttled
        && pending
        && *pending != m_floatingSizeConfigure->size;
    if (m_floatingSizeConfigure) {
      m_floatingSizeConfigure->throttled = false;
    }
    if (m_mapped && queued) {
      // A client may redraw only after release. Flush the final target once.
      sendFloatingSize((*pending)[0], (*pending)[1]);
      m_floatingSizeConfigure->throttled = false;
    }
    if (m_mapped && m_xsurface != nullptr) {
      syncXwaylandConfigure();
    }
    m_xwaylandResizeConfigurePending = false;
    m_pointerResizeSettling = pointerResize && m_floatingSizeConfigure.has_value();
  }

  void View::syncFloatingResizePosition() {
    // An attached dialog resizes around its centre, which its parent's layoutAttachments() keeps.
    if (!m_floating.anchor() || attached()) {
      return;
    }
    const bool committed = presentsCommittedSize();
    if (!committed && (sizeGrabActive() || sizeAnimating() || m_posX.animating() || m_posY.animating())) {
      // Client commits cannot reposition a move grab or retarget an animated trajectory.
      return;
    }
    // A pointer resize holds the opposite edges against the size the client drew.
    const wlr_box drawn = committedContentBox();
    const auto [width, height] = committed ? std::array{drawn.width, drawn.height} : floatingSize();
    const FloatingPoint content =
        anchoredContentOrigin(*m_floating.anchor(), m_floating.edges(), {0, 0, width, height});
    setPosition(content.x, content.y);
  }

  void View::adoptFloatingClientSize() {
    if (m_tiled || !m_mapped || scheduledFullscreen() || scheduledMaximized() || m_region || sizeGrabTracksPointer()) {
      return;
    }
    const auto requested = m_floating.pendingSize();
    const auto anchor = m_floating.anchor();
    const uint32_t edges = m_floating.edges();
    if (!retireFloatingSizeRequest()) {
      return;
    }
    const wlr_box geo = geometryBox();
    if (geo.width <= 0 || geo.height <= 0) {
      return;
    }
    // An opener's inset already scales from the size its client draws.
    if (!openingAnimationActive() && requested && (geo.width != (*requested)[0] || geo.height != (*requested)[1])) {
      beginResizeAnimation(geo.width, geo.height);
      if (anchor && !attached()) {
        const FloatingPoint origin = anchoredContentOrigin(*anchor, edges, geo);
        animateTo(origin.x, origin.y);
      }
    }
    if (scheduledSize().width != geo.width || scheduledSize().height != geo.height) {
      // Once the latest compositor size request is committed, a floating
      // client owns its size. Direct assignment avoids an echo configure.
      adoptScheduledSize(geo.width, geo.height);
      const wlr_box usable = floatingUsableArea();
      if (!requested
          && m_workspace != nullptr
          && m_workspace->layoutMode() == LayoutMode::Stacking
          && !m_floating.restoredOrigin(usable)
          && transientParent() == nullptr) {
        placeInUsableArea();
      } else {
        clampFloatingPosition();
      }
    }
  }

  void View::syncFloatingSurfaceClip() {
    if (m_tiled || scheduledFullscreen()) {
      return;
    }
    const wlr_box& geo = geometryBox();
    int width = scheduledSize().width;
    int height = scheduledSize().height;
    if (width <= 0) {
      width = currentSize().width;
    }
    if (height <= 0) {
      height = currentSize().height;
    }
    // Electron often keeps a wide buffer while tiled; without a clip, toggling float
    // would suddenly show the full surface.
    if (width > 0 && height > 0 && (geo.width > width || geo.height > height)) {
      const wlr_box clip{geo.x, geo.y, std::min(geo.width, width), std::min(geo.height, height)};
      setSurfaceTreeClip(&clip);
    } else {
      setSurfaceTreeClip(nullptr);
    }
    updateBlur();
    updateShadow();
  }
} // namespace umbriel
