#include "config/config.h"
#include "config/window_animation_style.h"
#include "core/animation_transition.h"
#include "core/log.h"
#include "input/cursor.h"
#include "input/seat.h"
#include "layer/layer_surface.h"
#include "layout/scrolling.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/effect_registry.h"
#include "scene/presentation_coords.h"
#include "scene/ssd_frame.h"
#include "scene/surface_blur.h"
#include "scene/update_batch.h"
#include "server/color_manager.h"
#include "server/server.h"
#include "view/foreign_toplevel.h"
#include "view/popup.h"
#include "view/view.h"
extern "C" {
#include <umbrielfx/render/effect.h>
}
#include "view/view_internal.h"
// clang-format off
#include <algorithm>
#include <cmath>
#include <utility>
#include "wlr.h"
// clang-format on
#include "workspace/scratchpad.h"
#include "workspace/workspace.h"
#include "xwayland/xwayland.h"

namespace umbriel {
  namespace {
    constexpr Logger kLog("view");

    wlr_fbox fractionalBox(const wlr_box& box) {
      return {
          static_cast<double>(box.x),
          static_cast<double>(box.y),
          static_cast<double>(box.width),
          static_cast<double>(box.height),
      };
    }

    DragPhysics::ResizeAxes toResizeAxes(uint32_t edges) {
      const int8_t x = (edges & WLR_EDGE_LEFT) != 0 ? -1 : ((edges & WLR_EDGE_RIGHT) != 0 ? 1 : 0);
      const int8_t y = (edges & WLR_EDGE_TOP) != 0 ? -1 : ((edges & WLR_EDGE_BOTTOM) != 0 ? 1 : 0);
      return {.x = x, .y = y};
    }
  } // namespace

  using view_detail::toplevelSurfaceTreeNode;

  void View::cancelPositionAnimation() {
    // Freeze wherever the node currently sits; callers use this to take over
    // positioning (drags, layout snaps) without a jump.
    m_posX.snap(layoutX() + m_fractionalX);
    m_posY.snap(layoutY() + m_fractionalY);
  }

  bool View::fadeComposited() const {
    // The taper shader only changes the shape. Minimize opacity stays on the surfaces.
    if (!m_fade.animating() || m_minimizeFade) {
      return false;
    }
    return m_customFade || (fadeEvent() != AnimationEvent::Scratchpad && m_windowsInBuiltinFade);
  }

  AnimationEvent View::fadeEvent() const {
    return (m_inScratchpad || m_scratchpadRestoreFade) ? AnimationEvent::Scratchpad : AnimationEvent::WindowsIn;
  }

  float View::effectiveOpacity() const {
    // Overshooting curves can push this past [0, 1]; wlr_scene_buffer_set_opacity asserts.
    const float ruleOpacity = scheduledFullscreen() && config().appearance.opaqueFullscreen
        ? 1.0F
        : static_cast<float>(m_ruleOpacity.current());
    const float fade = fadeComposited() ? 1.0F : m_fadeAlpha;
    return std::clamp(fade * ruleOpacity * m_dragOpacity * m_overviewOpacity, 0.0F, 1.0F);
  }

  float View::xwaylandOpacity() const { return m_xsurface != nullptr ? m_xsurface->opacity : 1.0F; }

  float View::surfaceOpacity() const { return effectiveOpacity() * xwaylandOpacity(); }

  bool View::fullscreenOpaque() const {
    wlr_surface* surface = rootSurface();
    if (const pixman_region32_t* shape = surfaceShape(surface)) {
      const pixman_box32_t bounds{0, 0, surface->current.width, surface->current.height};
      if (pixman_region32_contains_rectangle(shape, &bounds) != PIXMAN_REGION_IN) {
        return false;
      }
    }
    if (config().appearance.opaqueFullscreen) {
      return true;
    }
    if (m_ruleOpacity.current() < 1.0) {
      return false;
    }
    if (xwaylandOpacity() < 1.0F) {
      return false;
    }
    if (const wlr_alpha_modifier_surface_v1_state* clientAlpha = wlr_alpha_modifier_v1_get_surface_state(surface);
        clientAlpha != nullptr && clientAlpha->multiplier < 1.0) {
      return false;
    }
    const wlr_box& geometry = geometryBox();
    return geometry.width <= 0 || geometry.height <= 0 || !surfaceTransparent(surface, geometry);
  }

  void View::setFadeAlpha(float alpha) {
    // Overshooting curves can push this out of range; wlr_scene_buffer_set_opacity asserts opacity is in [0, 1].
    m_fadeAlpha = std::clamp(alpha, 0.0F, 1.0F);
    const SceneUpdateBatch batch(m_server->scene());
    applyEffectiveOpacity();
    const float effective = effectiveOpacity();
    // A composited fade captures the backdrop with the window; otherwise only surfaces carry the fade.
    m_presentation.setBackdropAlpha(fadeComposited() ? 1.0F : m_fadeAlpha);
    applyBorderColors();
    // The analytic fallback still follows the lifecycle fade. Shader-shaped
    // shadows get their opacity from captured pixels instead of this multiplier.
    const float shadowOpacity = fadeComposited() ? effective * m_fadeAlpha : effective;
    m_decoration.setAlpha(shadowOpacity, surfaceBlurAlpha());
    if (m_chromeAttachment != nullptr) {
      m_chromeAttachment->setAlpha(chromeAlpha());
    }
    if (m_ssdFrame != nullptr) {
      m_ssdFrame->setAlphas(chromeAlpha(), blurAlpha());
    }
    syncFocusShade();
  }

  void View::setOverviewOpacity(float opacity) {
    const float clamped = std::clamp(opacity, 0.0F, 1.0F);
    if (clamped == m_overviewOpacity) {
      return;
    }
    m_overviewOpacity = clamped;
    setFadeAlpha(m_fadeAlpha);
  }

  void View::applyOpacityTarget(double target) {
    const auto& opacityAnimation = windowsOpacityAnimation();
    const bool animate = m_mapped && config().animation.enabled && opacityAnimation.enabled;
    const auto now = static_cast<double>(m_server->animations().nowMsec());
    if (animate && m_ruleOpacity.target() != target) {
      m_ruleOpacity.tick(now);
      m_ruleOpacity.retarget(target, opacityAnimation.durationMs, opacityAnimation.curve);
      m_ruleOpacity.tick(now);
      scheduleFrame();
    } else if (!animate || m_ruleOpacity.target() != target) {
      m_ruleOpacity.snap(target);
    }
    setFadeAlpha(m_fadeAlpha);
    m_presentation.setFullscreenOpaque(fullscreenOpaque());
    updateBlur();
    if (m_workspace != nullptr) {
      m_workspace->syncViewPresentation(this);
    }
  }

  void View::setOpacityOverride(double opacity) {
    m_opacityOverride = std::clamp(opacity, 0.0, 1.0);
    applyOpacityTarget(*m_opacityOverride);
  }

  void View::modifyOpacityOverride(double delta) { setOpacityOverride(m_ruleOpacity.target() + delta); }

  void View::clearOpacityOverride() {
    if (!m_opacityOverride.has_value()) {
      return;
    }
    m_opacityOverride.reset();
    applyOpacityTarget(resolvedRules().opacity.value_or(1.0));
  }

  void View::applyEffectiveOpacity() {
    if (m_sceneTree == nullptr) {
      return;
    }
    // When a held snapshot masks this view without an active resize crossfade, hide the live surface so
    // semi-transparent surfaces do not double-composite. When a crossfade is bound, its empty output clip hides it
    // while letting frozen history capture the unattenuated pre-resize frame.
    const float opacity = m_heldSnapshotMasked && !m_resizeCrossfadeSlotBound ? 0.0F : surfaceOpacity();
    if (!wlr_scene_node_set_surface_opacity(&m_contentTree->node, opacity)) {
      kLog.error("failed to store compositor surface opacity");
      wl_resource_post_no_memory(rootSurface()->resource);
    }
  }

  void View::cancelFadeAnimation() {
    const bool wasAnimating = m_fade.animating();
    endMinimizeFade();
    m_fade.snap(1.0);
    m_scratchpadRestoreFade = false;
    setFadeAlpha(1.0F);
    releaseOpeningPresentation();
    // A snapped fade stops reporting progress; re-sync so the tick's gate
    // cannot leave the in-flight fade binding frozen at its last partial progress.
    if (wasAnimating) {
      syncAnimationEffects();
    }
  }

  bool View::openingAnimationActive() const {
    return m_mapped
        && fadeEvent() == AnimationEvent::WindowsIn
        && !m_minimizeFade
        && m_fade.animating()
        && m_fade.target() > m_fade.from()
        && !sizeGrabActive();
  }

  void View::releaseOpeningPresentation(bool completed, bool pointerTakeover) {
    if (!pointerTakeover) {
      dropOpeningInset();
    }
    if (completed) {
      adoptFloatingClientSize();
      if (m_mapped) {
        syncOwnedPresentation();
      }
    }
  }

  bool View::tiledOpeningActive() const {
    return m_mapped
        && fadeEvent() == AnimationEvent::WindowsIn
        && m_tiled
        && !layoutFullscreen()
        && m_workspace != nullptr
        && m_workspace->layout().columnOf(this) >= 0
        && m_fade.animating()
        && m_fade.target() > m_fade.from();
  }

  bool View::fullscreenOpeningActive() const {
    return m_mapped
        && fadeEvent() == AnimationEvent::WindowsIn
        && layoutFullscreen()
        && m_fade.animating()
        && m_fade.target() > m_fade.from();
  }

  bool View::floatingOpeningActive() const { return openingAnimationActive() && !m_tiled && !layoutFullscreen(); }

  wlr_fbox View::floatingOpeningBox() const {
    // The position the window rests at, or is animating through; its scene node carries the inset instead.
    const wlr_box& geometry = geometryBox();
    return {
        .x = m_posX.current(),
        .y = m_posY.current(),
        .width = static_cast<double>(geometry.width),
        .height = static_cast<double>(geometry.height),
    };
  }

  bool View::usesMinimizeTarget() const {
    return minimizeInsetActive() && m_minimizeTarget && config().animation.windowsMinimize.scale < 1.0;
  }

  float View::minimizeAlpha(float progress) const {
    if (!usesMinimizeTarget()) {
      return progress;
    }
    // Keep the window legible until the trailing edge reaches the target.
    const float t = std::clamp(progress * 4.0F, 0.0F, 1.0F);
    return t * t * (3.0F - 2.0F * t);
  }

  wlr_fbox View::minimizeTargetBox(wlr_fbox box, double progress) {
    wlr_fbox target = fractionalBox(*m_minimizeTarget);
    const auto transpose = [](wlr_fbox& rect) {
      std::swap(rect.x, rect.y);
      std::swap(rect.width, rect.height);
    };
    if (m_minimizeHorizontally) {
      transpose(box);
      transpose(target);
    }

    const double fit = std::min({target.width / box.width, target.height / box.height, 1.0});
    const double width = std::max(1.0, box.width * fit);
    const double height = std::max(1.0, box.height * fit);
    const double x = target.x + (target.width - width) / 2.0;
    const double y = target.y + (target.height - height) / 2.0;

    // Both ends follow the same clock, so reversing a moving window retraces the bend. Without a shader
    // both ends move together and the window still fits the target.
    const bool taper = m_server->effects().minimizeTaperShader() != nullptr;
    const double lead = taper ? progress * progress * progress : progress;
    const double trail = taper ? progress * (2.0 - progress) : progress;
    const bool below = y + height / 2.0 >= box.y + box.height / 2.0;
    const double first = below ? trail : lead;
    const double last = below ? lead : trail;
    const double top = std::lerp(y, box.y, first);
    const double bottom = std::lerp(y + height, box.y + box.height, last);
    const double leftA = std::lerp(x, box.x, first);
    const double rightA = std::lerp(x + width, box.x + box.width, first);
    const double leftB = std::lerp(x, box.x, last);
    const double rightB = std::lerp(x + width, box.x + box.width, last);

    // Keep scene damage tight around the bent window, with the shader's spans relative to that box.
    const double left = std::min(leftA, leftB);
    wlr_fbox bounds{left, top, std::max(rightA, rightB) - left, bottom - top};
    const auto relative = [&](double edge) { return static_cast<float>((edge - left) / bounds.width); };
    m_minimizeEdges = {relative(leftA), relative(rightA), relative(leftB), relative(rightB)};
    if (m_minimizeHorizontally) {
      transpose(bounds);
    }
    return bounds;
  }

  wlr_fbox View::openingInsetBox(const wlr_fbox& box) {
    wlr_fbox presented = box;
    if (minimizeInsetActive()) {
      const double progress = std::clamp(m_fade.current(), 0.0, 1.0);
      const double scale = config().animation.windowsMinimize.scale;
      if (usesMinimizeTarget() && box.width > 0 && box.height > 0) {
        return minimizeTargetBox(box, progress);
      }
      // Scale the box about the bottom center of the usable area, from `scale` up to rest; 1.0 leaves it in place.
      const double factor = std::lerp(scale, 1.0, progress);
      const wlr_box usable = floatingUsableArea();
      const double pointX = usable.x + (usable.width / 2.0);
      const double pointY = usable.y + usable.height;
      presented.x = pointX + ((box.x - pointX) * factor);
      presented.y = pointY + ((box.y - pointY) * factor);
      presented.width = box.width * factor;
      presented.height = box.height * factor;
    } else if (openingInsetActive()) {
      const double progress = std::clamp(m_fade.current(), 0.0, 1.0);
      const double scale = std::lerp(m_openingScale, 1.0, progress);
      presented.width = box.width * scale;
      presented.height = box.height * scale;
      presented.x = box.x + (box.width - presented.width) / 2;
      presented.y = box.y + (box.height - presented.height) / 2 + std::lerp(m_openingSlide, 0.0, progress);
    }
    presented.width = std::max(1.0, presented.width);
    presented.height = std::max(1.0, presented.height);
    return presented;
  }

  wlr_box View::fullscreenLayoutBox() const {
    if (m_workspace != nullptr) {
      const wlr_box box = m_workspace->fullscreenTargetBox(this);
      if (box.width > 0 && box.height > 0) {
        return box;
      }
    }
    return fullscreenArea();
  }

  std::optional<wlr_fbox> View::tiledMotionPresentationBox() const {
    if ((!tiledOpeningActive() && !m_layoutMotion)
        || m_presentedTiledBox.width <= 0
        || m_presentedTiledBox.height <= 0) {
      return std::nullopt;
    }
    return m_presentedTiledBox;
  }

  void View::dropOpeningInset() {
    if (!openingInsetPending()) {
      return;
    }
    m_openingScale = 1.0;
    m_openingSlide = 0;
    if (!m_mapped) {
      return;
    }
    // The inset moved the node off its resting origin; the caller settles the size.
    if (layoutFullscreen()) {
      const wlr_box area = fullscreenLayoutBox();
      if (area.width > 0 && area.height > 0) {
        setScenePosition(area.x, area.y);
      }
      return;
    }
    if (m_tiled && m_workspace != nullptr && m_workspace->layout().columnOf(this) >= 0) {
      const wlr_box slot = m_workspace->presentedTiledBox(this);
      setScenePosition(slot.x, slot.y);
    } else if (!m_tiled) {
      const wlr_fbox rest = floatingOpeningBox();
      setScenePosition(rest.x, rest.y);
    }
  }

  void View::beginMinimizeFade() {
    if (!wlr_scene_node_set_input_transparent(&m_sceneTree->node, m_minimized)) {
      wl_resource_post_no_memory(rootSurface()->resource);
    }
    if (!m_minimizeFade) {
      // From rest a minimize starts fully drawn and a restore fully hidden; a reversal continues from where it is.
      dropOpeningInset();
      m_fade.snap(m_minimized ? 1.0 : 0.0);
      m_minimizeFade = true;
      m_minimizeTarget = m_foreign != nullptr ? m_foreign->minimizeRectangle() : std::nullopt;
      if (m_minimizeTarget) {
        const wlr_box area = floatingUsableArea();
        const double x = m_minimizeTarget->x + m_minimizeTarget->width / 2.0 - area.x;
        const double y = m_minimizeTarget->y + m_minimizeTarget->height / 2.0 - area.y;
        m_minimizeHorizontally = std::min(x, area.width - x) < std::min(y, area.height - y);
      }
    }
    m_customFade = false;
    m_scratchpadRestoreFade = false;
    const auto& minimize = config().animation.windowsMinimize;
    m_fade.retarget(m_minimized ? 0.0 : 1.0, minimize.durationMs, minimize.curve);
    setFadeAlpha(minimizeAlpha(static_cast<float>(m_fade.current())));
    if (minimizeInsetActive()) {
      presentBox(floatingOpeningBox());
    }
    scheduleFrame();
  }

  void View::endMinimizeFade() {
    if (!m_minimizeFade) {
      return;
    }
    const bool inset = minimizeInsetActive();
    m_minimizeFade = false;
    wlr_scene_node_set_input_transparent(&m_sceneTree->node, false);
    if (m_minimized) {
      setNodeEnabled(false);
    }
    if (m_workspace != nullptr) {
      m_workspace->finishMinimizeHandoff();
    }
    m_fade.snap(1.0);
    setFadeAlpha(1.0F);
    if (inset && m_mapped) {
      const wlr_fbox rest = floatingOpeningBox();
      setScenePosition(rest.x, rest.y);
      finishSizeAnimation();
    }
  }

  wlr_box View::committedContentBox() const {
    wlr_box box = geometryBox();
    if (m_xsurface != nullptr) {
      return box;
    }
    if (currentFullscreen()) {
      // A game can shrink its window geometry on focus loss while a subsurface still fills the output.
      const ClientSize size = scheduledSize();
      if (box.width < size.width || box.height < size.height) {
        wlr_box extents{};
        wlr_surface_get_extents(rootSurface(), &extents);
        if (extents.x == box.x && extents.y == box.y && extents.width == size.width && extents.height == size.height) {
          return extents;
        }
      }
      return box;
    }
    if (!m_tiled) {
      return box;
    }
    // A client may ack a configure, render the new size into its buffer, and leave set_window_geometry at the old size
    // (Electron does, permanently). Presenting that stale box would crop the content the client just drew, so trust
    // the pixels: grow the box towards the size this view was configured to, never past what the surface holds.
    const wlr_surface_state& surface = rootSurface()->current;
    box.width = std::max(box.width, std::min(scheduledSize().width, surface.width - box.x));
    box.height = std::max(box.height, std::min(scheduledSize().height, surface.height - box.y));
    return box;
  }

  int View::presentedWidth(const wlr_box& target) const {
    if (presentsCommittedSize()) {
      const int committed = committedContentBox().width;
      return m_tiled ? std::min(committed, target.width) : committed;
    }
    if (sizeGrabActive()) {
      return target.width;
    }
    if (layoutPresentationOwned()) {
      return m_presentation.width();
    }
    if (currentFullscreen() || m_tiled || m_floating.pendingSize()) {
      return target.width;
    }
    return std::min(committedContentBox().width, target.width);
  }

  void View::trackPresentedSize(int width, int height) { m_presentation.track(width, height); }

  int View::presentedHeight(const wlr_box& target) const {
    if (presentsCommittedSize()) {
      const int committed = committedContentBox().height;
      return m_tiled ? std::min(committed, target.height) : committed;
    }
    if (sizeGrabActive()) {
      return target.height;
    }
    if (layoutPresentationOwned()) {
      return m_presentation.height();
    }
    if (currentFullscreen() || m_tiled || m_floating.pendingSize()) {
      return target.height;
    }
    return std::min(committedContentBox().height, target.height);
  }

  // Fullscreen chrome follows committed state. Transitions may scale the old buffer, while settled mismatched buffers
  // remain centered and cropped without distortion.

  void View::updateFullscreenPresentation(int width, int height, bool centerDrawn, uint32_t endEdges) {
    // Only xdg content: an X11 window's surface offset would disagree with the position its X clients are told.
    const wlr_box drawn = (centerDrawn || endEdges != 0) && m_toplevel != nullptr ? committedContentBox() : wlr_box{};
    const bool fullscreen = currentFullscreen();
    wlr_scene_node* surfaceNode = toplevelSurfaceTreeNode(m_contentTree, rootSurface());
    const wlr_box geometry = fullscreen ? committedContentBox() : geometryBox();
    m_presentation.updateFullscreen(
        fullscreen, width, height, surfaceNode, geometry, drawn.width, drawn.height, endEdges
    );
    if (m_xsurface != nullptr && !fullscreen && surfaceNode != nullptr) {
      wlr_scene_node_set_position(surfaceNode, -geometry.x, -geometry.y);
    }
  }

  uint32_t View::edgeDragEndEdges(const wlr_box& target) {
    const Cursor* cursor = m_server->cursor();
    if (m_toplevel == nullptr || cursor == nullptr || !cursor->grab().isEdgeResizingWorkspace(m_workspace)) {
      m_edgeDragStart.reset();
      return 0;
    }
    const wlr_box start = m_edgeDragStart.value_or(target);
    m_edgeDragStart = start;
    uint32_t edges = 0;
    if (std::abs(target.x - start.x) > std::abs(target.x + target.width - start.x - start.width)) {
      edges |= WLR_EDGE_RIGHT;
    }
    if (std::abs(target.y - start.y) > std::abs(target.y + target.height - start.y - start.height)) {
      edges |= WLR_EDGE_BOTTOM;
    }
    return edges;
  }

  void View::applyPresentedCrop(const wlr_box& content, const wlr_box& surfaceClip) {
    m_presentation.applyCrop(m_contentTree, rootSurface(), geometryBox(), content, surfaceClip);
    m_presentedCropActive = true;
    syncXwaylandShape();
  }

  void View::resetPresentedSurface() {
    m_presentation.resetCrop(m_contentTree, rootSurface());
    m_presentedCropActive = false;
    // Clear the subsurface clip so the next syncViewPresentation re-applies the resting clip through a real
    // reconfigure: an unchanged clip box early-outs and would leave the animated src/dst behind.
    setSurfaceTreeClip(nullptr);
  }

  void View::applyPresentedSize() {
    // A dragged window is out of the layout's hands, so it derives its own
    // presentation instead of going through the workspace below.
    if (const Cursor* cursor = m_server->cursor(); cursor != nullptr && cursor->grab().isDraggingView(this)) {
      applyDragPresentation();
      return;
    }
    // Buffer scale + crop is derived in applyPresentation (applyPresentedCrop) via syncViewPresentation below, so the
    // animated size and the presented crop are always applied together instead of fighting over dest_size.
    const int width = m_presentation.width();
    const int height = m_presentation.height();
    updateBorderGeometry(width, height);
    if (!scheduledFullscreen()) {
      updateShadow(width, height);
    }
    updateBlur(width, height);
    syncOwnedPresentation();
  }

  void View::syncOwnedPresentation() {
    if (const Cursor* cursor = m_server->cursor(); cursor != nullptr && cursor->grab().isDraggingView(this)) {
      applyDragPresentation();
      return;
    }
    if (m_attachedTo != nullptr) {
      m_attachedTo->layoutAttachments();
      return;
    }
    if (m_workspace != nullptr) {
      m_workspace->syncViewPresentation(this);
    }
  }

  void View::applyDragPresentation() {
    // Clearing a float's region requests its normal size before the client can redraw. Keep the entire frame at that
    // requested size throughout the grab, including commits and stationary pointer frames.
    const auto size =
        !m_tiled && !sizeAnimating() ? floatingSize() : std::array{m_presentation.width(), m_presentation.height()};
    applyPresentation({
        .x = layoutX(),
        .y = layoutY(),
        .width = size[0],
        .height = size[1],
    });
  }

  void View::finishSizeAnimation() {
    if ((!currentFullscreen() && m_tiled) || m_floating.pendingSize()) {
      if (!m_layoutMotion) {
        // An opener's last frame may already round to the resting size. track()
        // preserves those fractional dimensions, so explicitly release them at rest.
        m_presentation.setSize(m_presentation.width(), m_presentation.height());
      }
      resetPresentedSurface();
      applyPresentedSize();
      return;
    }
    const wlr_box content = committedContentBox();
    m_presentation.setSize(content.width, content.height);
    resetPresentedSurface();
    updateBorderGeometry();
    updateBlur();
    updateShadow();
    syncOwnedPresentation();
  }

  void View::cancelSizeAnimation() {
    if (!layoutPresentationOwned()) {
      return;
    }
    m_layoutPresentationHeld = false;
    if (m_layoutMotion) {
      m_workspace->releaseLayoutMotion(this);
      m_layoutMotion = false;
    }
    dropOpeningInset();
    const wlr_box content = committedContentBox();
    m_presentation.setRegion(content.width, content.height);
    finishSizeAnimation();
  }

  bool View::sizeGrabActive() const {
    const Cursor* cursor = m_server->cursor();
    if (cursor == nullptr) {
      return false;
    }
    return cursor->grab().isDraggingView(this) || sizeGrabTracksPointer();
  }

  bool View::sizeGrabTracksPointer() const {
    const Cursor* cursor = m_server->cursor();
    return cursor != nullptr
        && (cursor->grab().isResizingView(this) || cursor->grab().isResizingWorkspace(m_workspace));
  }

  bool View::presentsCommittedSize() const { return sizeGrabTracksPointer() || m_pointerResizeSettling; }

  void View::enterDragPresentation(bool preservePendingSize) {
    if (!preservePendingSize) {
      clearFloatingSizeRequest();
    }
    cancelPositionAnimation();
    m_dragOpacity = config().appearance.dragOpacity;
    setDragHintVisible(false);
    setFadeAlpha(m_fadeAlpha);
    if (m_inScratchpad) {
      // A scratchpad lifted over fullscreen sits above the drag tree's usual place; keep the member above its backdrop.
      m_server->sceneRoots().liftDragAbove(SceneRoot::Scratchpads);
    } else if (m_pinned) {
      m_server->sceneRoots().liftDragAbove(SceneRoot::Pinned);
    } else if (m_workspace != nullptr && m_workspace->floatingLayerRaised()) {
      m_server->sceneRoots().liftDragAbove(SceneRoot::Fullscreen);
    }
    setSceneParent(m_server->sceneRoots().tree(SceneRoot::Drag));
    setNodeEnabled(true);
    resetSurfaceClip();
    raiseToTop();
  }

  void View::setDragHintVisible(bool visible) {
    // A translucent drag or a hint below the window needs the live scene, outside the cached background blur.
    const bool live = visible || m_dragOpacity < 1.0F;
    if (m_dragBlurLive == live) {
      return;
    }
    m_dragBlurLive = live;
    m_decoration.setBlurLive(live);
    if (m_ssdFrame != nullptr) {
      m_ssdFrame->setBlurLive(live);
    }
  }

  DragPhysics::Tuning View::dragTuning() const {
    const auto& drag = config().animation.windowsDrag;
    return DragPhysics::Tuning{
        .stiffness = static_cast<float>(drag.stiffness),
        .damping = static_cast<float>(drag.damping),
        .coupling = static_cast<float>(drag.coupling),
        .pointerResponse = static_cast<float>(drag.pointerResponse),
        .maxDisplacementPx = static_cast<float>(drag.maxDisplacementPx),
        .settleAfterPauseS = drag.settleAfterPauseS,
    };
  }

  bool View::beginDragPhysics(double localX, double localY) {
    // Null while animations or physics are off, or when the program failed to compile: the window stays rigid.
    if (m_server->effects().deformationShader() == nullptr || !config().animation.windowsDrag.physics) {
      return false;
    }
    m_dragResizeAxes = {};
    m_dragGrabX = localX;
    m_dragGrabY = localY;
    const std::optional<DragFit> fit = dragPhysicsFit();
    if (!fit) {
      return false;
    }
    m_dragBounds = fit->bounds;
    m_dragPhysicsMode = DragPhysicsMode::Drag;
    m_dragPhysics.begin(
        static_cast<float>(fit->bounds.width), static_cast<float>(fit->bounds.height), fit->grab[0], fit->grab[1],
        m_dragPhysics.active() ? m_dragPhysics.transitionId() : nextAnimationTransitionId(), dragTuning()
    );
    return true;
  }

  void View::beginResizePhysics(uint32_t edges) {
    if (m_server->effects().deformationShader() == nullptr || !config().animation.windowsResize.physics) {
      return;
    }
    const DragPhysics::ResizeAxes axes = toResizeAxes(edges);
    if (!axes.active()) {
      return;
    }
    const std::optional<wlr_box> bounds = dragPhysicsBounds();
    if (!bounds) {
      return;
    }
    m_dragBounds = *bounds;
    m_dragResizeAxes = axes;
    m_dragPhysicsMode = DragPhysicsMode::Resize;
    const std::array<float, 2> pin = DragPhysics::resizePin(axes);
    m_dragPhysics.begin(
        static_cast<float>(bounds->width), static_cast<float>(bounds->height), pin[0], pin[1],
        m_dragPhysics.active() ? m_dragPhysics.transitionId() : nextAnimationTransitionId(), dragTuning()
    );
  }

  void View::setDragPhysicsGrab(double localX, double localY) {
    m_dragGrabX = localX;
    m_dragGrabY = localY;
    fitDragPhysics(true);
  }

  void View::fitDragPhysics(bool grabMoved) {
    if (!m_dragPhysics.grabbed() && !m_dragPhysics.active()) {
      return;
    }
    const std::optional<DragFit> fit = dragPhysicsFit();
    if (!fit || (!grabMoved && wlr_box_equal(&fit->bounds, &m_dragBounds))) {
      return;
    }
    // The sheet spans the box the drag slot draws over, which follows presented resizes and decorations.
    m_dragBounds = fit->bounds;
    m_dragPhysics.resize(
        static_cast<float>(fit->bounds.width), static_cast<float>(fit->bounds.height), fit->grab[0], fit->grab[1]
    );
  }

  void View::stepResizePhysics() {
    if (!m_dragPhysics.grabbed() || !m_dragResizeAxes.active()) {
      return;
    }
    const std::optional<wlr_box> bounds = dragPhysicsBounds();
    if (!bounds || wlr_box_equal(&*bounds, &m_dragBounds)) {
      return;
    }
    const auto dw = static_cast<float>(bounds->width - m_dragBounds.width);
    const auto dh = static_cast<float>(bounds->height - m_dragBounds.height);
    m_dragBounds = *bounds;
    const std::array<float, 2> pin = DragPhysics::resizePin(m_dragResizeAxes);
    m_dragPhysics.resize(static_cast<float>(bounds->width), static_cast<float>(bounds->height), pin[0], pin[1]);
    const bool wasActive = m_dragPhysics.active();
    m_dragPhysics.moveResize(dw, dh, m_dragResizeAxes);
    wakeDragPhysics(wasActive);
  }

  std::optional<wlr_box> View::dragPhysicsBounds() const {
    wlr_box bounds{};
    if (!wlr_scene_node_effect_bounds(&m_contentTree->node, &bounds)) {
      return std::nullopt;
    }
    return bounds;
  }

  std::optional<View::DragFit> View::dragPhysicsFit() const {
    const std::optional<wlr_box> bounds = dragPhysicsBounds();
    if (!bounds) {
      return std::nullopt;
    }
    // The bounds are content-tree-local; the grab is frame-local.
    const auto grab = DragPhysics::grabIn(
        static_cast<float>(bounds->x), static_cast<float>(bounds->y), static_cast<float>(bounds->width),
        static_cast<float>(bounds->height), m_dragGrabX - m_contentTree->node.x, m_dragGrabY - m_contentTree->node.y
    );
    return DragFit{.bounds = *bounds, .grab = grab};
  }

  bool View::dragPhysicsOn(const DesktopOutput* output) const {
    double x = 0.0;
    double y = 0.0;
    if (output == nullptr || !sceneNodePresentationCoords(&m_contentTree->node, &x, &y)) {
      return false;
    }
    const int expand = dragPhysicsExpand();
    const wlr_box drawn{
        static_cast<int>(std::lround(x)) + m_dragBounds.x - expand,
        static_cast<int>(std::lround(y)) + m_dragBounds.y - expand, m_dragBounds.width + 2 * expand,
        m_dragBounds.height + 2 * expand
    };
    const wlr_box outputBox = output->layoutBox();
    wlr_box overlap{};
    return wlr_box_intersection(&overlap, &drawn, &outputBox);
  }

  int View::dragPhysicsExpand() const { return static_cast<int>(std::ceil(m_dragPhysics.displacementBound())) + 2; }

  bool View::dragPhysicsEnabled() const {
    if (m_server->effects().deformationShader() == nullptr) {
      return false;
    }
    switch (m_dragPhysicsMode) {
    case DragPhysicsMode::Drag:
      return config().animation.windowsDrag.physics;
    case DragPhysicsMode::Resize:
      return config().animation.windowsResize.physics;
    case DragPhysicsMode::None:
      return false;
    }
    return false;
  }

  void View::resetDragPhysics() {
    m_dragPhysics = DragPhysics{};
    m_dragResizeAxes = {};
    m_dragPhysicsMode = DragPhysicsMode::None;
    if (m_dragSlotBound && m_contentTree != nullptr) {
      wlr_scene_node_set_animation(&m_contentTree->node, FX_SLOT_DRAG, nullptr, nullptr);
      m_dragSlotBound = false;
    }
  }

  void View::wakeDragPhysics(bool wasActive) {
    if (!m_dragPhysics.active()) {
      return;
    }
    if (!wasActive) {
      // Integration starts at the motion that wakes the sheet.
      m_dragPhysicsMsec = static_cast<double>(m_server->animations().nowMsec());
    }
    scheduleFrame();
  }

  void View::moveDragPhysics(double dx, double dy) {
    if (!m_dragPhysics.grabbed()) {
      return;
    }
    const bool wasActive = m_dragPhysics.active();
    m_dragPhysics.move(static_cast<float>(dx), static_cast<float>(dy));
    wakeDragPhysics(wasActive);
  }

  void View::endDragPhysics() {
    m_dragPhysics.release();
    // The resting re-home's wait covers the reparents the release issues.
    m_releaseRehomeArmed = true;
  }

  void View::endResizePhysics() {
    if (!m_dragResizeAxes.active()) {
      return;
    }
    if (!dragPhysicsEnabled()) {
      resetDragPhysics();
      return;
    }
    stepResizePhysics();
    if (!m_pointerResizeSettling) {
      m_dragPhysics.release();
      m_dragResizeAxes = {};
    }
  }

  void View::restoreHomePresentation() {
    // The drag derived its own presented size and crop; drop them so the
    // resting presentation below is re-applied through a real reconfigure.
    resetPresentedSurface();
    m_dragOpacity = 1.0F;
    setDragHintVisible(false);
    setFadeAlpha(m_fadeAlpha);
    if (m_pinned) {
      restorePinnedSceneParent();
      if (m_workspace != nullptr) {
        m_workspace->syncViewPresentation(this);
      }
      return;
    }

    setSceneParent(homeTree());
    if (m_workspace == nullptr) {
      setNodeEnabled(m_mapped && m_onActiveWorkspace);
      return;
    }
    setNodeEnabled(m_mapped && m_onActiveWorkspace);
    m_workspace->restackFloatingViews();
    if (m_mapped) {
      m_workspace->syncViewPresentation(this);
    }
  }

  void View::beginResizeAnimation(int width, int height, bool allowFullscreen) {
    const Overview* overview = m_server->overview();
    const bool presentedInOverview = overview != nullptr && overview->active() && m_workspace != nullptr;
    if (!m_mapped
        || (!m_onActiveWorkspace && !presentedInOverview)
        || (m_workspace == nullptr && !allowFullscreen)
        || (!allowFullscreen && (scheduledFullscreen() || currentFullscreen()))
        || width <= 0
        || height <= 0) {
      return;
    }
    // Nothing presented yet (first map): the fade-in covers the appear.
    if (m_presentation.width() <= 0 || m_presentation.height() <= 0) {
      return;
    }
    if (sizeGrabTracksPointer()
        || (!m_presentation.animating() && width == m_presentation.width() && height == m_presentation.height())) {
      return;
    }
    if (m_presentation.targeting(width, height)) {
      return;
    }
    const auto& animation = config().animation;
    const auto& resize = windowsResizeAnimation();
    if (!animation.enabled || !resize.enabled) {
      m_presentation.setSize(width, height);
      m_presentation.setRegion(width, height);
      applyPresentedSize();
      return;
    }
    m_presentation.animateTo(width, height, resize.durationMs, resize.curve);
    beginResizeCrossfade();
    syncAnimationEffects();
    scheduleFrame();
  }

  void View::setPosition(int x, int y) {
    setLayoutTarget(x, y);
    setScenePosition(x, y);
  }

  void View::snapPosition(int x, int y) { setPosition(x, y); }

  void View::setLayoutTarget(int x, int y) {
    const bool changed = layoutTargetX() != x || layoutTargetY() != y;
    m_posX.snap(x);
    m_posY.snap(y);
    m_positioned = true;
    if (m_mapped && !m_tiled && changed) {
      m_server->stateEvents().changed(StateEvent::Windows);
    }
  }

  void View::presentTiledBox(const wlr_box& box) { presentTiledBox(fractionalBox(box)); }

  void View::presentTiledBox(const wlr_fbox& box, std::optional<int> anchorX, std::optional<int> anchorY) {
    m_presentedTiledBox = box;
    presentBox(box, anchorX, anchorY);
  }

  void View::placePresentedBox(const wlr_box& box) { placePresentedBox(fractionalBox(box)); }

  void View::placePresentedBox(const wlr_fbox& box, std::optional<int> anchorX, std::optional<int> anchorY) {
    const wlr_fbox presented = openingInsetBox(box);
    setScenePosition(
        presented.x, presented.y, presented.width == box.width ? anchorX : std::nullopt,
        presented.height == box.height ? anchorY : std::nullopt
    );
    m_presentation.setSize(presented.width, presented.height);
  }

  void View::presentBox(const wlr_box& box) { presentBox(fractionalBox(box)); }

  void View::presentBox(const wlr_fbox& box, std::optional<int> anchorX, std::optional<int> anchorY) {
    if ((tiledOpeningActive() || fullscreenOpeningActive() || floatingOpeningActive()) && m_presentation.animating()) {
      // windows_in owns lifecycle composition. A resize tween started by the admitting arrange would otherwise win
      // shader selection and apply a second windows_move over the workspace-owned logical presentation.
      m_presentation.setRegion(m_presentation.width(), m_presentation.height());
    }
    placePresentedBox(box, anchorX, anchorY);
    applyPresentedSize();
    if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
      overview->onViewPresentationChanged(this);
    }
    syncAnimationEffects();
  }

  void View::deferTiledOpening() {
    if (m_tiledOpeningDeferred || !m_mapped) {
      return;
    }
    m_tiledOpeningDeferred = true;
    m_fade.snap(0.0);
    setFadeAlpha(0.0F);
    setNodeEnabled(false);
    syncAnimationEffects();
  }

  void View::resumeTiledOpening() {
    if (!m_tiledOpeningDeferred) {
      return;
    }
    m_tiledOpeningDeferred = false;
    if (!m_mapped) {
      return;
    }

    const auto& animation = config().animation;
    const auto& open = windowsInAnimation();
    const std::string* inEffect = animationEffectOverride(AnimationEvent::WindowsIn);
    const bool customShader = m_server->effects().animationEffect(AnimationEvent::WindowsIn, inEffect) != nullptr;
    m_customFade = animation.enabled && open.enabled && customShader;
    m_windowsInBuiltinFade = animation.enabled && open.enabled && !customShader && !open.isSlide();
    m_windowsInSlide = open.isSlide();
    m_openingScale = 1.0;
    m_openingSlide = 0;
    if (!animation.enabled || !open.enabled || (open.style == WindowAnimationStyle::None && !customShader)) {
      m_fade.snap(1.0);
      setFadeAlpha(1.0F);
    } else {
      m_fade.snap(0.0);
      m_fade.retarget(1.0, open.durationMs, open.curve);
      setFadeAlpha(0.0F);
      if (!m_customFade && (open.style == WindowAnimationStyle::Popin || open.style == WindowAnimationStyle::Zoom)) {
        m_openingScale = std::clamp(open.style == WindowAnimationStyle::Zoom ? 0.5 : open.scale, 0.0, 1.0);
      }
      scheduleFrame();
    }
    setNodeEnabled(m_onActiveWorkspace);
    syncAnimationEffects();
  }

  void View::beginLayoutMotion(float direction) {
    // The motion owns the presented size from here; a size tween still running would overwrite it on its next tick.
    m_presentation.setRegion(m_presentation.width(), m_presentation.height());
    m_layoutPresentationHeld = false;
    m_layoutMotion = true;
    m_layoutMotionDirection = direction;
  }

  void View::beginResizeCrossfade() {
    m_resizeCrossfadeStartMsec.reset();
    if (m_server->effects().resizeCrossfadeShader() == nullptr) {
      m_resizeCrossfadeTransitionId = 0;
      return;
    }
    m_resizeCrossfadeTransitionId = nextAnimationTransitionId();
  }

  void View::setHeldSnapshotMasking(bool masked) {
    if (m_heldSnapshotMasked == masked) {
      return;
    }
    m_heldSnapshotMasked = masked;
    if (m_sceneTree == nullptr) {
      return;
    }
    applyEffectiveOpacity();
    if (wlr_scene_node* surfaceNode = toplevelSurfaceTreeNode(m_contentTree, rootSurface())) {
      const wlr_box empty{};
      wlr_scene_node_set_animation_output_clip(surfaceNode, masked && m_resizeCrossfadeSlotBound ? &empty : nullptr);
    }
  }

  void View::requestTiledSize(int width, int height) {
    const wlr_box content = committedContentBox();
    const wlr_surface* surface = rootSurface();
    m_tiledSizeRequest = TiledSizeRequest{
        .serial = configureSize(width, height),
        .width = width,
        .height = height,
        .base = {.width = content.width, .height = content.height},
        .baseBuffer = surface != nullptr
            ? ClientSize{.width = surface->current.width, .height = surface->current.height}
            : ClientSize{},
    };
  }

  bool View::settleTiledSizeRequest() {
    if (!m_tiledSizeRequest) {
      return true;
    }
    const TiledSizeRequest& request = *m_tiledSizeRequest;
    if (!configureSettled(request.serial)) {
      return false;
    }
    const wlr_box content = committedContentBox();
    const bool exact = content.width == request.width && content.height == request.height;
    // A client may settle on a size of its own inside the request (cell-sized terminals, resize increments, rounding).
    const bool changed = content.width != request.base.width || content.height != request.base.height;
    // A new window geometry over the buffer drawn for the old size is not a redraw.
    const wlr_surface* surface = rootSurface();
    const bool unchanged = request.width == request.base.width && request.height == request.base.height;
    const bool redrawn = unchanged
        || surface == nullptr
        || surface->current.width != request.baseBuffer.width
        || surface->current.height != request.baseBuffer.height;
    if (!redrawn || (!exact && !changed)) {
      return false;
    }
    m_tiledSizeRequest.reset();
    if (m_layoutPresentationHeld) {
      m_layoutPresentationHeld = false;
      resetPresentedSurface();
    }
    return true;
  }

  void View::completeLayoutMotion(const wlr_box& target) {
    if (!m_layoutMotion && !m_layoutPresentationHeld) {
      return;
    }
    m_layoutMotion = false;
    m_layoutPresentationHeld = !settleTiledSizeRequest();
    presentTiledBox(target);
    if (!m_layoutPresentationHeld) {
      finishSizeAnimation();
    }
    syncAnimationEffects();
  }

  void View::endLayoutMotion() {
    if (!m_layoutMotion && !m_layoutPresentationHeld) {
      return;
    }
    m_layoutMotion = false;
    m_layoutPresentationHeld = false;
    m_resizeCrossfadeTransitionId = 0;
    m_resizeCrossfadeStartMsec.reset();
    if (tiledOpeningActive() && m_workspace != nullptr) {
      presentTiledBox(m_workspace->presentedTiledBox(this));
    } else {
      dropOpeningInset();
      finishSizeAnimation();
    }
    // Clears the windows_move and windows_resize effects on the frame the motion ends.
    syncAnimationEffects();
  }

  void View::animateFadeTo(float toAlpha, int durationMs, const AnimationCurve& curve) {
    m_scratchpadRestoreFade = false;
    m_customFade = m_inScratchpad && m_server->effects().animationEffect(AnimationEvent::Scratchpad) != nullptr;
    m_fade.snap(m_fadeAlpha);
    m_fade.retarget(toAlpha, durationMs, curve);
    scheduleFrame();
  }

  void View::beginScratchpadRestoreFade(int durationMs, const AnimationCurve& curve) {
    // The view has already left the pad, so `m_inScratchpad` can no longer choose the event: the restore is the second
    // half of the pad's fade and keeps its slot, its effect and its curve.
    m_scratchpadRestoreFade = true;
    m_customFade = m_server->effects().animationEffect(AnimationEvent::Scratchpad) != nullptr;
    setFadeAlpha(0.0F);
    m_fade.snap(0.0);
    m_fade.retarget(1.0, durationMs, curve);
    scheduleFrame();
  }

  void View::setDragPosition(int x, int y, bool updateTarget) {
    if (updateTarget) {
      setPosition(x, y);
      return;
    }
    const bool changed = layoutX() != x || layoutY() != y;
    setScenePosition(x, y);
    if (m_mapped && (!m_tiled || m_server->cursor()->grab().toplevelDragView() == this) && changed) {
      m_server->stateEvents().changed(StateEvent::Windows);
    }
  }

  void View::animateTo(int x, int y) {
    if (m_mapped && !m_tiled && (layoutTargetX() != x || layoutTargetY() != y)) {
      m_server->stateEvents().changed(StateEvent::Windows);
    }
    // First placement snaps: the node starts at the default (0,0) world origin, so animating would fly the window
    // across the layout on open. The fade-in covers the appear instead.
    const Overview* overview = m_server->overview();
    const bool presentedInOverview = overview != nullptr && overview->active() && m_workspace != nullptr;
    if (!m_mapped || (!m_onActiveWorkspace && !presentedInOverview) || !m_positioned) {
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
    const auto& move = windowsMoveAnimation();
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
    scheduleFrame();
  }

  void View::syncAnimationEffects(
      wlr_scene_tree* target, wlr_scene_node* border, wlr_scene_node* surface, const BorderEffectGate* gate,
      DesktopOutput* cardOutput, float scale, wlr_scene_blur* backdrop, wlr_scene_blur* titlebarBackdrop
  ) {
    const bool ownTrees = target == nullptr;
    if (ownTrees) {
      target = m_contentTree;
      backdrop = m_decoration.blurNode();
      titlebarBackdrop = m_ssdFrame != nullptr ? m_ssdFrame->blurNode() : nullptr;
      if (m_decoration.borderTree() != nullptr) {
        border = &m_decoration.borderTree()->node;
      }
    }
    if (target == nullptr) {
      return;
    }
    // A fade that has finished no longer owns its event: the view goes back to the slot its membership chooses, so a
    // later opening or pad fade binds its own program. The binding below then clears the slot the override used.
    if (m_scratchpadRestoreFade && !m_fade.animating()) {
      m_scratchpadRestoreFade = false;
    }
    if (!m_mapped) {
      wlr_scene_node_clear_animations(&target->node);
      if (ownTrees) {
        if (m_resizeCrossfadeSlotBound) {
          if (wlr_scene_node* surfaceNode = toplevelSurfaceTreeNode(m_contentTree, rootSurface())) {
            wlr_scene_node_set_animation(surfaceNode, FX_SLOT_WINDOWS_RESIZE, nullptr, nullptr);
          }
        }
        m_dragSlotBound = false;
        m_resizeCrossfadeSlotBound = false;
        m_resizeCrossfadeTransitionId = 0;
        m_resizeCrossfadeStartMsec.reset();
      }
      if (border != nullptr) {
        wlr_scene_node_clear_animations(border);
      }
      m_effects.detach();
      return;
    }
    // Resizes and reflow bind the windows_move slot too, so a window whose own windows_move is off clears its effect.
    static const std::string kNoEffect;
    const bool moveEnabled =
        resolvedRules().animationWindowsMoveEnabled.value_or(config().animation.windowsMove.enabled);
    const std::string* moveEffect = moveEnabled ? animationEffectOverride(AnimationEvent::WindowsMove) : &kNoEffect;
    const std::string* dimEffect = animationEffectOverride(AnimationEvent::DimUnfocused);
    const std::string* inEffect =
        fadeEvent() == AnimationEvent::Scratchpad ? nullptr : animationEffectOverride(AnimationEvent::WindowsIn);
    const std::string* borderEffectOverride = animationEffectOverride(AnimationEvent::Border);
    const bool inBuiltinFade = fadeEvent() != AnimationEvent::Scratchpad && m_windowsInBuiltinFade;
    if (m_posX.animating() || m_posY.animating() || m_presentation.animating()) {
      const auto& movement = m_posX.animating() ? m_posX : (m_posY.animating() ? m_posY : m_presentation.animation());
      m_server->effects().bindAnimation(&target->node, AnimationEvent::WindowsMove, movement, 0.0F, moveEffect);
    } else if (
        const AnimatedValue* motion =
            m_layoutMotion && m_workspace != nullptr ? m_workspace->layoutMotionValue() : nullptr;
        motion != nullptr
    ) {
      m_server->effects().bindAnimation(
          &target->node, AnimationEvent::WindowsMove, *motion, m_layoutMotionDirection, moveEffect
      );
    } else {
      m_server->effects().bindAnimation(
          &target->node, AnimationEvent::WindowsMove, m_presentation.animation(), 0.0F, moveEffect
      );
    }
    // Crossfade the frozen pre-resize client surface into the resized live surface over a fixed short duration,
    // independent of the resize curve or duration so slow animations never ghost. Attaching to the surface tree
    // (not m_contentTree) leaves borders and the SSD title bar sharp and unstretched at the live frame size.
    if (ownTrees) {
      constexpr int kResizeCrossfadeMs = 60;
      wlr_scene_node* surfaceNode = toplevelSurfaceTreeNode(m_contentTree, rootSurface());
      fx_effect_shader* resizeShader = m_server->effects().resizeCrossfadeShader();
      const bool layoutWaiting = m_layoutMotion && m_workspace != nullptr && m_workspace->layoutMotionWaiting();
      const bool layoutResizeActive =
          m_layoutMotion && m_workspace != nullptr && (layoutWaiting || m_workspace->layoutSizeAnimating());
      const bool floatingResizeActive = m_presentation.animating() && !openingInsetActive();
      const bool crossfadeActive = surfaceNode != nullptr
          && resizeShader != nullptr
          && m_resizeCrossfadeTransitionId != 0
          && !presentsCommittedSize()
          && (layoutResizeActive || floatingResizeActive);
      float crossfade = 1.0F;
      if (crossfadeActive) {
        if (layoutWaiting) {
          crossfade = 0.0F;
        } else {
          const auto now = static_cast<double>(m_server->animations().nowMsec());
          if (!m_resizeCrossfadeStartMsec) {
            m_resizeCrossfadeStartMsec = now;
          }
          const int durationMs = std::min(kResizeCrossfadeMs, std::max(1, config().animation.windowsResize.durationMs));
          crossfade = static_cast<float>(std::max(0.0, now - *m_resizeCrossfadeStartMsec) / durationMs);
        }
      }
      if (crossfadeActive && crossfade < 1.0F) {
        fx_animation_parameters parameters{};
        parameters.progress = crossfade;
        parameters.linear_progress = crossfade;
        parameters.direction = 1.0F;
        parameters.transition_id = m_resizeCrossfadeTransitionId;
        parameters.freeze_history = true;
        wlr_scene_node_set_animation(surfaceNode, FX_SLOT_WINDOWS_RESIZE, resizeShader, &parameters);
        const wlr_box empty{};
        wlr_scene_node_set_animation_output_clip(surfaceNode, m_heldSnapshotMasked ? &empty : nullptr);
        if (!m_resizeCrossfadeSlotBound) {
          m_resizeCrossfadeSlotBound = true;
          applyEffectiveOpacity();
        }
      } else if (m_resizeCrossfadeSlotBound) {
        if (surfaceNode != nullptr) {
          wlr_scene_node_set_animation_output_clip(surfaceNode, nullptr);
          wlr_scene_node_set_animation(surfaceNode, FX_SLOT_WINDOWS_RESIZE, nullptr, nullptr);
        }
        m_resizeCrossfadeSlotBound = false;
        m_resizeCrossfadeTransitionId = 0;
        m_resizeCrossfadeStartMsec.reset();
        applyEffectiveOpacity();
      }
    }
    if (ownTrees && (m_dragPhysics.active() || m_dragPhysics.grabbed()) && !dragPhysicsEnabled()) {
      resetDragPhysics();
    }
    // Only the view's own content tree deforms; overview cards stay rigid.
    if (ownTrees && m_dragPhysics.active()) {
      fx_animation_parameters parameters{};
      parameters.progress = 1.0F;
      parameters.linear_progress = 1.0F;
      parameters.direction = 1.0F;
      parameters.transition_id = m_dragPhysics.transitionId();
      parameters.expand = dragPhysicsExpand();
      if (fx_uniform* sheet =
              fx_parameters_add_uniform(&parameters, "umbriel_deformation", FX_UNIFORM_VEC2, DragPhysics::kPoints)) {
        const DragPhysics::Sheet coefficients = m_dragPhysics.normalizedPolynomial();
        for (int i = 0; i < DragPhysics::kPoints; ++i) {
          sheet->floats[i * 2] = coefficients[i][0];
          sheet->floats[i * 2 + 1] = coefficients[i][1];
        }
      }
      wlr_scene_node_set_animation(&target->node, FX_SLOT_DRAG, m_server->effects().deformationShader(), &parameters);
      m_dragSlotBound = true;
    } else if (ownTrees && m_dragSlotBound) {
      wlr_scene_node_set_animation(&target->node, FX_SLOT_DRAG, nullptr, nullptr);
      m_dragSlotBound = false;
    }
    m_server->effects().bindAnimation(&target->node, AnimationEvent::DimUnfocused, m_focusDim, 0.0F, dimEffect);
    const AnimationEvent fade = fadeEvent();
    if (m_minimizeFade) {
      // Minimize owns the lifecycle slot until the window reaches its destination.
      fx_effect_shader* shader = ownTrees && usesMinimizeTarget() ? m_server->effects().minimizeTaperShader() : nullptr;
      fx_animation_parameters parameters{};
      if (shader != nullptr) {
        parameters.transition_id = m_fade.transitionId();
        parameters.direction = m_minimizeHorizontally ? -1.0F : 1.0F;
        if (fx_uniform* edges = fx_parameters_add_uniform(&parameters, "umbriel_minimize_edges", FX_UNIFORM_VEC4, 1)) {
          std::ranges::copy(m_minimizeEdges, edges->floats);
        }
      }
      wlr_scene_node_set_animation(&target->node, static_cast<unsigned>(fade), shader, shader ? &parameters : nullptr);
    } else {
      m_server->effects().bindAnimation(&target->node, fade, m_fade, 0.0F, inEffect, inBuiltinFade);
    }
    wlr_scene_node_set_animation(
        &target->node,
        static_cast<unsigned>(
            fade == AnimationEvent::Scratchpad ? AnimationEvent::WindowsIn : AnimationEvent::Scratchpad
        ),
        nullptr, nullptr
    );
    m_server->effects().bindAnimation(
        border, AnimationEvent::Border, m_borderColorAnim, m_borderFocusedState ? 1.0F : -1.0F, borderEffectOverride
    );
    // Persistent effects. With none configured this costs one string check per slot and never reads the clock.
    if (m_effects.configured() || m_effects.needsSurface()) {
      wlr_scene_node* captureSurface = nullptr;
      if (ownTrees && m_effects.needsSurface()) {
        surface = toplevelSurfaceTreeNode(m_contentTree, rootSurface());
        captureSurface = captureTree() != nullptr ? toplevelSurfaceTreeNode(captureTree(), rootSurface()) : nullptr;
      }
      const BorderEffectGate ownGate{
          .focused = m_borderFocusedState,
          .allowUnfocused = borderUnfocused(),
          .decorated = decorated(),
          .urgent = m_urgent,
          .fullscreen = scheduledFullscreen(),
      };
      DesktopOutput* output = cardOutput != nullptr ? cardOutput : currentOutput();
      const std::array backdrops{
          backdrop != nullptr ? &backdrop->node : nullptr,
          titlebarBackdrop != nullptr ? &titlebarBackdrop->node : nullptr,
      };
      std::vector<wlr_scene_node*> popupBackdrops;
      if (ownTrees
          && !m_effects.backdropName().empty()
          && m_toplevel != nullptr
          && !wl_list_empty(&m_toplevel->base->popups)) {
        popupBackdrops.assign(backdrops.begin(), backdrops.end());
        forEachPopupSurface(
            [](wlr_surface* surface, int, int, void* data) {
              const Popup* popup = Popup::fromSurface(surface);
              if (popup != nullptr && popup->blurNode() != nullptr) {
                static_cast<std::vector<wlr_scene_node*>*>(data)->push_back(&popup->blurNode()->node);
              }
            },
            &popupBackdrops
        );
      }
      m_effects.apply({
          .surface = surface,
          .border = border,
          .backdrops = popupBackdrops.empty() ? std::span<wlr_scene_node* const>(backdrops)
                                              : std::span<wlr_scene_node* const>(popupBackdrops),
          .captureSurface = captureSurface,
          .gate = gate != nullptr ? *gate : ownGate,
          .scale = scale,
          .seconds = m_effects.configured() && output != nullptr ? output->effectSeconds() : 0.0F,
#ifdef UMBRIEL_HARNESS
          .clockAdvancing = !m_server->animations().frozen(),
#endif
          .output = output,
          .outputBox = output != nullptr ? output->layoutBox() : wlr_box{},
      });
    }
  }

  bool View::advanceBackgroundTick(int64_t nowMsec, int interval, int& remaining) {
    bool due = false;
    if (!m_lastBackgroundTickMsec) {
      m_lastBackgroundTickMsec = nowMsec;
    } else if (nowMsec >= *m_lastBackgroundTickMsec + interval) {
      due = true;
      *m_lastBackgroundTickMsec += interval;
      if (nowMsec >= *m_lastBackgroundTickMsec + interval) {
        *m_lastBackgroundTickMsec = nowMsec;
      }
    }
    remaining = static_cast<int>(*m_lastBackgroundTickMsec + interval - nowMsec);
    return due;
  }

  void View::shiftPresentedPosition(double dx, double dy) {
    const double x = layoutX() + m_fractionalX + dx;
    const double y = layoutY() + m_fractionalY + dy;
    setScenePosition(x, y);
    m_posX.snap(x);
    m_posY.snap(y);
  }

  bool View::tickAnimations(double nowMsec) {
    bool active = false;
    bool openingFinished = false;
    const DesktopOutput* animationOutput = currentOutput();
    const double pixelsPerUnit = animationOutput != nullptr ? animationOutput->wlr()->scale : 1.0;
    const wlr_box outputBox = animationOutput != nullptr ? animationOutput->layoutBox() : wlr_box{};
    int parentX = 0;
    int parentY = 0;
    if (m_sceneTree->node.parent != nullptr) {
      wlr_scene_node_coords(&m_sceneTree->node.parent->node, &parentX, &parentY);
    }
    const double originX = outputBox.x - parentX;
    const double originY = outputBox.y - parentY;
    const double shownWidth = !presentsCommittedSize() && m_presentation.width() == m_presentedBox.width
        ? std::max(1.0, m_presentation.fractionalWidth())
        : m_presentedBox.width;
    const double shownHeight = !presentsCommittedSize() && m_presentation.height() == m_presentedBox.height
        ? std::max(1.0, m_presentation.fractionalHeight())
        : m_presentedBox.height;
    m_positionAlignmentX.update(m_posX, shownWidth, pixelsPerUnit, originX, sizeAnimating());
    m_positionAlignmentY.update(m_posY, shownHeight, pixelsPerUnit, originY, sizeAnimating());
    const auto& positionAlignmentX = m_positionAlignmentX;
    const auto& positionAlignmentY = m_positionAlignmentY;

    // Size alignment uses the position endpoints, not a grid that moves on every tick.
    const auto sizeOrigins = [pixelsPerUnit](
                                 const AnimatedValue& position, double origin, double shown,
                                 const PositionPixelAlignment& alignment
                             ) {
      if (!position.animating()) {
        return ViewPresentation::PositionOrigins{origin - shown, origin - shown, origin - shown, origin - shown};
      }

      const double from = position.pixelAlignedCurrent(pixelsPerUnit, origin, alignment.target, alignment.from);
      const double to =
          origin + alignment.target.value_or(std::round((position.target() - origin) * pixelsPerUnit)) / pixelsPerUnit;
      return ViewPresentation::PositionOrigins{
          origin - position.current(),
          origin - position.target(),
          origin - from,
          origin - to,
      };
    };

    auto sizeOriginsX = sizeOrigins(m_posX, originX, m_sceneTree->node.x + m_fractionalX, positionAlignmentX);
    auto sizeOriginsY = sizeOrigins(m_posY, originY, m_sceneTree->node.y + m_fractionalY, positionAlignmentY);

    // Disable sibling size animations during a tiled resize, so they do not
    // trail the pointer while clients acknowledge successive configures.
    const Cursor* cursor = m_server->cursor();
    if (cursor != nullptr && cursor->grab().isResizingWorkspace(m_workspace) && sizeAnimating()) {
      cancelSizeAnimation();
    }

    const bool movedX = m_posX.tick(nowMsec);
    const bool movedY = m_posY.tick(nowMsec);
    // A fixed-size move shares the near and far edges' rounding cells. During
    // resizing, ViewPresentation reserves the other half of the rounding margin.
    static_cast<void>(m_posX.finishPixelAlignedSpringTail(
        pixelsPerUnit, originX, positionAlignmentX.target, positionAlignmentX.from, positionAlignmentX.roundingMargin
    ));
    static_cast<void>(m_posY.finishPixelAlignedSpringTail(
        pixelsPerUnit, originY, positionAlignmentY.target, positionAlignmentY.from, positionAlignmentY.roundingMargin
    ));
    if (movedX || movedY) {
      setScenePosition(
          m_posX.pixelAlignedCurrent(pixelsPerUnit, originX, positionAlignmentX.target, positionAlignmentX.from),
          m_posY.pixelAlignedCurrent(pixelsPerUnit, originY, positionAlignmentY.target, positionAlignmentY.from)
      );
      // Clips are derived from the node's current position; refresh them as the
      // node moves or partial-visibility trims land displaced.
      syncOwnedPresentation();
      if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
        overview->onViewPresentationChanged(this);
      }
      active = m_posX.animating() || m_posY.animating();
    }

    // A position can settle on this tick. Keep the resize's starting origins,
    // but use the logical endpoint now actually shown by the scene node.
    if (!m_posX.animating()) {
      sizeOriginsX.to = originX - (m_sceneTree->node.x + m_fractionalX);
      sizeOriginsX.presentedTo = sizeOriginsX.to;
    }
    if (!m_posY.animating()) {
      sizeOriginsY.to = originY - (m_sceneTree->node.y + m_fractionalY);
      sizeOriginsY.presentedTo = sizeOriginsY.to;
    }
    sizeOriginsX.animating = m_posX.animating();
    sizeOriginsY.animating = m_posY.animating();

    std::optional<double> targetWidthPixels;
    std::optional<double> targetHeightPixels;
    if (animationOutput != nullptr
        && scheduledFullscreen()
        && m_presentation.targeting(outputBox.width, outputBox.height)) {
      int width = 0;
      int height = 0;
      wlr_output_transformed_resolution(animationOutput->wlr(), &width, &height);

      // Only a fullscreen endpoint at this output's origin owns its exact last pixel.
      if (layoutTargetX() + parentX == outputBox.x) {
        targetWidthPixels = width;
      }
      if (layoutTargetY() + parentY == outputBox.y) {
        targetHeightPixels = height;
      }
    }

    if (m_presentation.tick(
            nowMsec, pixelsPerUnit, sizeOriginsX.from, sizeOriginsY.from, targetWidthPixels, targetHeightPixels,
            sizeOriginsX, sizeOriginsY
        )) {
      applyPresentedSize();
      if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
        overview->onViewPresentationChanged(this);
      }
      if (sizeAnimating()) {
        active = true;
      } else if (cursor == nullptr || !cursor->grab().isDraggingView(this)) {
        // A drag keeps the size it retargeted to: settling on committed
        // geometry here would snap the window back until the client acks.
        finishSizeAnimation();
      }
    }

    if (m_fade.tick(nowMsec)) {
      m_customFade = m_customFade
          && m_fade.animating()
          && m_server->effects().animationEffect(
                 fadeEvent(),
                 fadeEvent() == AnimationEvent::Scratchpad ? nullptr
                                                           : animationEffectOverride(AnimationEvent::WindowsIn)
             ) != nullptr;
      const float rawAlpha = std::clamp(static_cast<float>(m_fade.current()), 0.0F, 1.0F);
      const bool builtInSlide =
          fadeEvent() == AnimationEvent::WindowsIn && !m_minimizeFade && !m_customFade && m_windowsInSlide;
      // Keep the window visible through more of its travel so slide is clearly distinct from fade.
      const float alpha = builtInSlide ? std::sqrt(rawAlpha) : rawAlpha;
      setFadeAlpha(m_minimizeFade ? minimizeAlpha(alpha) : alpha);
      if (Overview* overview = m_server->overview(); overview != nullptr && overview->active()) {
        overview->onViewPresentationChanged(this);
      }
      // A fresh tiled opener owns its final slot while the fade runs. After a later admission, an already positioned
      // opener can instead receive intermediate logical boxes from windows_move. Popin/zoom applies its inset to either
      // box, and a custom shader stays composed over the lifecycle presentation.
      const bool finishingTiledOpen = m_mapped
          && fadeEvent() == AnimationEvent::WindowsIn
          && m_tiled
          && !layoutFullscreen()
          && m_workspace != nullptr
          && m_workspace->layout().columnOf(this) >= 0
          && m_fade.target() > m_fade.from();
      // A fullscreen opener is presented inside the output box its layout assigned, which the arrange that follows
      // its map owns, and a floating one inside its position at the size its client draws now. Styles without an inset
      // leave the node where it rests.
      const bool insetFullscreenOpen = openingInsetPending()
          && m_mapped
          && fadeEvent() == AnimationEvent::WindowsIn
          && layoutFullscreen()
          && m_fade.target() > m_fade.from();
      const bool insetFloatingOpen = openingInsetPending()
          && m_mapped
          && fadeEvent() == AnimationEvent::WindowsIn
          && !m_tiled
          && !layoutFullscreen()
          && m_fade.target() > m_fade.from();
      if (m_minimizeFade) {
        if (!m_fade.animating()) {
          endMinimizeFade();
        } else if (minimizeInsetActive()) {
          presentBox(floatingOpeningBox());
        }
      } else if (insetFullscreenOpen) {
        if (fullscreenOpeningActive()) {
          presentBox(fullscreenLayoutBox());
        } else {
          dropOpeningInset();
          finishSizeAnimation();
        }
      } else if (insetFloatingOpen) {
        if (floatingOpeningActive()) {
          presentBox(floatingOpeningBox());
        } else {
          dropOpeningInset();
          finishSizeAnimation();
        }
      } else if (finishingTiledOpen && !m_layoutMotion) {
        if (tiledOpeningActive()) {
          presentTiledBox(m_workspace->presentedTiledBox(this));
        } else {
          dropOpeningInset();
          finishSizeAnimation();
        }
      }
      active = active || m_fade.animating();
      openingFinished = m_mapped
          && fadeEvent() == AnimationEvent::WindowsIn
          && !m_fade.animating()
          && m_fade.target() > m_fade.from();
    }
    if (m_focusDim.tick(nowMsec)) {
      if (m_server->effects().animationPreset(
              AnimationEvent::DimUnfocused, animationEffectOverride(AnimationEvent::DimUnfocused)
          )
          == nullptr) {
        m_focusDim.finishQuantizedSpringTail(AnimatedValue::kAlphaQuantizationSteps);
      }
      syncFocusShade();
      active = active || m_focusDim.animating();
    }
    const bool opacityChanged = m_ruleOpacity.tick(nowMsec);
    if (opacityChanged) {
      m_ruleOpacity.finishQuantizedSpringTail(AnimatedValue::kAlphaQuantizationSteps);
    }
    const bool blurChanged = m_ruleBlur.tick(nowMsec);
    if (opacityChanged || blurChanged) {
      setFadeAlpha(m_fadeAlpha);
      m_presentation.setFullscreenOpaque(fullscreenOpaque());
      updateBlur();
      if (m_workspace != nullptr) {
        m_workspace->syncViewPresentation(this);
      }
      active = active || m_ruleOpacity.animating() || m_ruleBlur.animating();
    }
    if (m_modalShadeAlpha.tick(nowMsec)) {
      m_modalShadeAlpha.finishQuantizedSpringTail(AnimatedValue::kAlphaQuantizationSteps);
      syncModalShade();
      active = active || m_modalShadeAlpha.animating();
    }

    const bool innerChanged = m_borderColorAnim.tick(nowMsec);
    const bool outerChanged = m_outerBorderColorAnim.tick(nowMsec);
    if (innerChanged || outerChanged) {
      applyBorderColors();
      active = active || m_borderColorAnim.animating() || m_outerBorderColorAnim.animating();
    }
    if (dragSheetDisplaced()) {
      if (!dragPhysicsEnabled()) {
        // Without the program (physics turned off), the window stays rigid for the rest of the drag.
        resetDragPhysics();
      } else {
        if (m_dragResizeAxes.active()) {
          stepResizePhysics();
        } else {
          fitDragPhysics(false);
        }
        if (m_dragPhysics.active()) {
          // The vblank a frame ticks from can precede the instant the sheet woke, so a step never runs backwards.
          const double elapsed = std::max(0.0, nowMsec - m_dragPhysicsMsec);
          m_dragPhysicsMsec = std::max(m_dragPhysicsMsec, nowMsec);
          // The stall guard compares against the output's refresh period; 0 when the output reports none.
          const DesktopOutput* output = currentOutput();
          const int refreshMhz = output != nullptr ? output->wlr()->refresh : 0;
          const double cadenceS = refreshMhz > 0 ? 1000.0 / refreshMhz : 0.0;
          const bool stillActive = m_dragPhysics.tick(elapsed / 1000.0, cadenceS);
          active = stillActive || active;
          if (!stillActive && !m_dragPhysics.grabbed()) {
            m_dragPhysicsMode = DragPhysicsMode::None;
          }
        }
      }
    }
    if (openingFinished) {
      releaseOpeningPresentation(true);
      active = hasActiveAnimations() || active;
    }
    // The wait lands in the tick the spring settles (a later tick may never come),
    // or earlier while the overview needs the home tree. A displaced view always
    // animates on some output, so this backstop cannot starve.
    m_releaseRehomeArmed = false;
    if (m_pendingHomeParent != nullptr
        && (!dragSheetDisplaced() || (m_server->overview() != nullptr && m_server->overview()->active()))) {
      flushReleaseRehome();
      if (m_workspace != nullptr && !m_pinned) {
        m_workspace->restackFloatingViews();
        if (m_mapped) {
          m_workspace->syncViewPresentation(this);
        }
      }
    }
    syncAnimationEffects();
    if (!active && m_mapped && m_xsurface != nullptr) {
      syncXwaylandConfigure();
    }
    return active;
  }

  bool View::animatesOn(const DesktopOutput* output) const {
    // A dragged window's sheet draws on every output its box reaches.
    if (m_dragPhysics.active() && dragPhysicsOn(output)) {
      return true;
    }
    const Workspace* workspace = m_workspace;
    if (workspace != nullptr && workspace->group() != nullptr) {
      return workspace->group()->output() == output;
    }
    // Scratchpad views have no workspace; fall back to the output we are physically on.
    return currentOutput() == output;
  }

  bool View::hasActiveAnimations() const {
    return m_posX.animating()
        || m_posY.animating()
        || sizeAnimating()
        || m_fade.animating()
        || m_borderColorAnim.animating()
        || m_outerBorderColorAnim.animating()
        || m_ruleOpacity.animating()
        || m_ruleBlur.animating()
        || m_focusDim.animating()
        || m_modalShadeAlpha.animating()
        || m_dragPhysics.active();
  }

  wlr_box View::fullscreenArea() const {
    DesktopOutput* output = nullptr;
    if (m_workspace != nullptr && m_workspace->group() != nullptr) {
      output = m_workspace->group()->output();
    }
    if (output == nullptr) {
      output = currentOutput();
    }
    wlr_output* wlrOutput = output != nullptr ? output->wlr() : m_server->desktopOutputs().preferredWlr();
    wlr_box fullArea{};
    wlr_output_layout_get_box(m_server->desktopOutputs().layout(), wlrOutput, &fullArea);
    return fullArea;
  }

  CloseSnapshotId View::beginCloseAnimation(Workspace* resolvedWorkspace) {
    if (!m_mapped
        || presentationSuppressed()
        || !m_onActiveWorkspace
        || m_server->sessionState().hidden()
        || (m_server->overview() != nullptr && m_server->overview()->active())) {
      return kInvalidCloseSnapshot;
    }
    auto close = windowsOutAnimation();
    if (!close) {
      // Only a tiled window needs to hold its last frame until the workspace reflows.
      if (!m_tiled || m_workspace == nullptr) {
        return kInvalidCloseSnapshot;
      }
      close = CloseSnapshotOverrides{.held = true};
    }
    return captureSnapshot(std::move(*close), true, resolvedWorkspace);
  }

  CloseSnapshotId View::captureHeldSnapshot() {
    if (!m_mapped
        || presentationSuppressed()
        || !m_onActiveWorkspace
        || m_server->sessionState().hidden()
        || (m_server->overview() != nullptr && m_server->overview()->active())) {
      return kInvalidCloseSnapshot;
    }
    return captureSnapshot({.held = true}, false);
  }

  CloseSnapshotId
  View::captureSnapshot(CloseSnapshotOverrides overrides, bool withShadow, Workspace* resolvedWorkspace) {
    // A dialog has no workspace of its own, so its pad was resolved before the attachment link was released.
    Workspace* workspace = resolvedWorkspace != nullptr ? resolvedWorkspace : m_workspace;
    DesktopOutput* output =
        workspace != nullptr && workspace->group() != nullptr ? workspace->group()->output() : currentOutput();
    if (output == nullptr) {
      return kInvalidCloseSnapshot;
    }

    // Under the output's clipped root, so a snapshot of a view straddling the shared edge stays contained while it
    // fades; a scratchpad snapshot is reparented below into the pad's tree, whose clip (or lack of one) the live member
    // already follows. Server::removeOutput purges this output's snapshots before the DesktopOutput is destroyed. The
    // tree remains at the captured presented box in output-root coordinates; the buffers keep their offsets inside the
    // content subtree.
    wlr_scene_tree* snap = wlr_scene_tree_create(output->viewRoot());
    if (snap == nullptr) {
      return kInvalidCloseSnapshot;
    }
    wlr_scene_node_set_position(&snap->node, m_presentedBox.x, m_presentedBox.y);
    if (!wlr_scene_node_copy_fractional_transform_for_snapshot(&snap->node, &m_sceneTree->node)) {
      wlr_scene_node_destroy(&snap->node);
      return kInvalidCloseSnapshot;
    }
    if (!umbrielfx_scene_node_share_capture_policy(&snap->node, &m_sceneTree->node)) {
      wlr_scene_node_destroy(&snap->node);
      return kInvalidCloseSnapshot;
    }
    wlr_scene_tree* content = wlr_scene_tree_create(snap);
    if (content == nullptr) {
      wlr_scene_node_destroy(&snap->node);
      return kInvalidCloseSnapshot;
    }

    std::vector<BorderSnapshot> snapBorders;
    m_decoration.snapshotBorders(
        snap, m_borderColorAnim.current(), m_outerBorderColorAnim.current(), effectiveOpacity(), snapBorders
    );
    if (m_ssdFrame != nullptr && titleBarHeight() > 0) {
      m_ssdFrame->snapshot(snap);
    }

    // Copy client surfaces. Chrome snapshots already own their label buffers.
    struct CopyCtx {
      wlr_scene_tree* snap;
      ColorManager* colorManager;
      int rootX;
      int rootY;
      int buffersCopied;
    };
    CopyCtx ctx{content, m_server->colorManager(), m_contentTree->node.x, m_contentTree->node.y, 0};
    wlr_scene_node_for_each_buffer(
        &m_contentTree->node,
        [](wlr_scene_buffer* src, int sx, int sy, void* data) {
          auto* c = static_cast<CopyCtx*>(data);
          if (src->buffer == nullptr || !src->node.enabled) {
            return;
          }
          wlr_scene_surface* sceneSurface = wlr_scene_surface_try_from_buffer(src);
          if (sceneSurface == nullptr) {
            return;
          }
          wlr_scene_buffer* copy = wlr_scene_buffer_create(c->snap, src->buffer);
          if (copy == nullptr) {
            return;
          }
          wlr_scene_node_set_position(&copy->node, sx - c->rootX, sy - c->rootY);
          if (src->dst_width > 0 && src->dst_height > 0) {
            wlr_scene_buffer_set_dest_size(copy, src->dst_width, src->dst_height);
          }
          if (src->src_box.width > 0 && src->src_box.height > 0) {
            wlr_scene_buffer_set_source_box(copy, &src->src_box);
          }
          wlr_scene_buffer_set_transform(copy, src->transform);
          wlr_scene_buffer_set_corner_radii(copy, src->corners);
          wlr_scene_buffer_set_corner_box(copy, &src->corner_box);
          wlr_scene_buffer_set_opacity(copy, src->opacity);
          wlr_scene_node_set_clip_region(&copy->node, wlr_scene_node_get_clip_region(&src->node));
          wlr_scene_buffer_copy_color(copy, src);
          if (c->colorManager != nullptr) {
            c->colorManager->applySurfaceDescriptionToBuffer(sceneSurface->surface, copy);
          }
          ++c->buffersCopied;
        },
        &ctx
    );

    if (ctx.buffersCopied == 0) {
      wlr_scene_node_destroy(&snap->node);
      return kInvalidCloseSnapshot;
    }
    // The copy keeps the unfocused shade, so a window closing unfocused does not brighten as it goes.
    if (m_focusShade != nullptr && m_focusShade->node.enabled) {
      if (wlr_scene_rect* shade =
              wlr_scene_rect_create(content, m_focusShade->width, m_focusShade->height, m_focusShade->color)) {
        shade->accepts_input = false;
        wlr_scene_node_set_position(&shade->node, m_focusShade->node.x, m_focusShade->node.y);
        wlr_scene_rect_set_corner_radii(shade, m_focusShade->corners);
      }
    }

    wlr_scene_node_copy_animations_for_snapshot(&snap->node, &m_contentTree->node);
    // Window and overlay effects live on the surface tree; the snapshot's content tree takes them over with time
    // frozen. Clear any in-flight resize crossfade from the snapshot copy.
    if (m_effects.needsSurface()) {
      if (wlr_scene_node* surface = toplevelSurfaceTreeNode(m_contentTree, rootSurface())) {
        wlr_scene_node_copy_animations_for_snapshot(&content->node, surface);
        wlr_scene_node_set_animation(&content->node, FX_SLOT_WINDOWS_RESIZE, nullptr, nullptr);
      }
    }
    // A close snapshot owns its windows_out lifecycle. Keep a possible interrupted windows_in effect, but do not
    // freeze windows_move into the snapshot.
    wlr_scene_node_set_animation(&snap->node, static_cast<unsigned>(AnimationEvent::WindowsMove), nullptr, nullptr);
    const auto shadow = withShadow
        ? m_decoration.snapshotShadow(output->viewRoot(), &snap->node, m_decoration.shadowPooled())
        : ShadowSnapshot{};
    const CloseSnapshotId id = m_server->closeSnapshots().add(
        output,
        {.tree = snap,
         .content = content,
         .borders = std::move(snapBorders),
         .box = m_presentedBox,
         .shadow = shadow,
         .frame = chromeFrame()},
        std::move(overrides)
    );
    // A pad draws its members above its dim rect and blur, so a fading member joins the pad's own tree. The pad
    // workspace then hides and fades it with the pad.
    if (id != kInvalidCloseSnapshot && workspace != nullptr && workspace->scratchpad()) {
      if (wlr_scene_tree* padTree = workspace->tree(); padTree != nullptr) {
        if (shadow.tree != nullptr) {
          wlr_scene_node_reparent(&shadow.tree->node, padTree);
        }
        wlr_scene_node_reparent(&snap->node, padTree);
      }
      // The copied buffers and chrome already carry the pad's fade as it stood here; the pad's later fades apply
      // relative to this, so an interrupted show does not attenuate the capture twice.
      if (const ScratchpadManager* scratchpads = m_server->scratchpadManager(); scratchpads != nullptr) {
        m_server->closeSnapshots().find(id)->setFadeReference(scratchpads->fadeFor(workspace));
      }
    }
    wlr_output_schedule_frame(output->wlr());
    return id;
  }

  void View::setSurfaceTreeClip(const wlr_box* clip) {
    // Clip only the toplevel subsurface tree. Calling set_clip on the xdg root also stamps that clip onto popup
    // children (wrong coords → cut-off menus), and clearing clip on border/popup trees asserts when they have no
    // subsurface tree.
    if (wlr_scene_node* surfaceNode = toplevelSurfaceTreeNode(m_contentTree, rootSurface())) {
      wlr_scene_subsurface_tree_set_clip(surfaceNode, clip);
    } else if (clip == nullptr) {
      wlr_scene_subsurface_tree_set_clip(&m_contentTree->node, nullptr);
    }
    // Fullscreen policy can change the compositor multiplier even when the clip stays the same.
    applyEffectiveOpacity();
    syncXwaylandShape();
  }

  void View::resetSurfaceClip() {
    // Fullscreen must not keep a copied tile clip (that freezes usable-area size and leaves a bar-sized gap). Use
    // scheduled (not current): on leave, scheduled clears immediately while current lags until the client acks.
    const bool fullscreen = scheduledFullscreen();
    const wlr_box content = committedContentBox();
    syncCaptureClip();
    trackPresentedSize(content.width, content.height);
    if (!fullscreen && !m_tiled) {
      syncFloatingSurfaceClip();
      applyCornerRadius();
      updateBorderGeometry();
      return;
    }
    const wlr_box* clip = (!fullscreen && m_tiled) ? &content : nullptr;
    setSurfaceTreeClip(clip);
    applyCornerRadius();
    updateBorderGeometry();
    updateBlur();
    updateShadow();
  }

  void View::applyFullscreenLayout(bool animate) {
    const wlr_box fullArea = fullscreenArea();
    if (fullArea.width <= 0 || fullArea.height <= 0) {
      return;
    }
    if (scheduledSize().width != fullArea.width || scheduledSize().height != fullArea.height) {
      configureSize(fullArea.width, fullArea.height);
    }
    if (fullscreenOpeningActive()) {
      // windows_in owns the node position and the presented size until the fade ends; the layout owns only the box
      // they are derived from.
      setLayoutTarget(fullArea.x, fullArea.y);
      placePresentedBox(fullArea);
    } else if (animate) {
      beginResizeAnimation(fullArea.width, fullArea.height, true);
      animateTo(fullArea.x, fullArea.y);
    } else if (!m_posX.animating() && !m_posY.animating()) {
      setPosition(fullArea.x, fullArea.y);
    }

    applyPresentation({.x = layoutX(), .y = layoutY(), .width = fullArea.width, .height = fullArea.height});
  }

  void View::applyPresentation(const wlr_box& target) {
    const bool committedSize = presentsCommittedSize();
    // Only a running size animation scales the buffer. At rest, and while a layout motion only moves the window, a
    // tile's buffer is drawn 1:1, centered in the tile when it is smaller.
    const bool layoutWaiting = m_layoutMotion && m_workspace != nullptr && m_workspace->layoutMotionWaiting();
    const bool layoutResizing =
        m_layoutMotion && m_workspace != nullptr && (layoutWaiting || m_workspace->layoutSizeAnimating());
    const bool stretch =
        !committedSize && (m_presentation.animating() || layoutResizing || openingInsetActive() || sizeGrabActive());
    const wlr_box& geometry = geometryBox();
    const uint32_t endEdges = edgeDragEndEdges(target);
    // Stay inside the tile while geometry lags configure (Electron often stays wide).
    const wlr_box content{
        .x = target.x,
        .y = target.y,
        .width = (endEdges & WLR_EDGE_RIGHT) != 0 ? target.width : presentedWidth(target),
        .height = (endEdges & WLR_EDGE_BOTTOM) != 0 ? target.height : presentedHeight(target),
    };
    // Fullscreen centers in the output tile; a tile centers in the box it is presented at, which a held or moving
    // window keeps at its starting size.
    if (currentFullscreen()) {
      updateFullscreenPresentation(target.width, target.height);
    } else {
      updateFullscreenPresentation(content.width, content.height, m_tiled && !stretch && !committedSize, endEdges);
    }
    if (currentFullscreen()) {
      // The backdrop is the window's own letterbox, so it follows the presented box rather than the tile: a window
      // scaling into or out of fullscreen carries its surround instead of sitting in an output-wide one. The output's
      // clipped root scissors whatever hangs over a shared edge.
      m_presentation.setBackdropBox(0, 0, content.width, content.height);
    }
    m_presentedBox = content;
    trackPresentedSize(content.width, content.height);

    // The presented box in surface coordinates. The fullscreen offsets center a buffer that does not match the tile.
    // Popup children stay unclipped in setSurfaceTreeClip so context menus can extend past the window edge.
    const wlr_box surfaceClip{
        .x = geometry.x - m_presentation.offsetX(),
        .y = geometry.y - m_presentation.offsetY(),
        .width = content.width,
        .height = content.height,
    };
    if (!stretch && m_presentedCropActive) {
      // The clip below crops 1:1, but an unchanged clip box would keep the scaled crop programmed before.
      resetPresentedSurface();
    }
    setSurfaceTreeClip(&surfaceClip);
    if (stretch) {
      // The scene clip crops 1:1. Position and scale the buffers before deriving their node-relative corner boxes.
      applyPresentedCrop(content, surfaceClip);
    }
    applyCornerRadius();
    updateBorderGeometry(content.width, content.height);
    updateShadow();
    updateBlur(content.width, content.height);
    syncModalShade();
    layoutAttachments();
    syncFractionalPresentation();
  }
} // namespace umbriel
