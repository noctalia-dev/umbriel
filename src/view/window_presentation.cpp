#include "view/window_presentation.h"

#include "config/config.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "view/animation_rules.h"
#include "view/pointer_hold.h"
#include "view/view.h"
#include "view/view_capture.h"
#if UMBRIEL_HAS_XWAYLAND
#include "view/xwayland_role.h"
#endif
#include "wlr.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

namespace umbriel {

  WindowPresentation::WindowPresentation(View& view, Overview& overview, const PointerHold& hold)
      : m_view(view), m_overview(overview), m_hold(hold) {}

  std::optional<wlr_fbox> WindowPresentation::tiledMotionBox() const {
    if ((!m_view.fade().tiledOpening() && !m_layoutMotion) || m_tiledBox.width <= 0 || m_tiledBox.height <= 0) {
      return std::nullopt;
    }
    return m_tiledBox;
  }

  wlr_box WindowPresentation::contentBox() const {
    wlr_box box = m_view.role().geometry();
    if (m_view.role().xwayland() != nullptr) {
      return box;
    }
    if (m_view.role().currentFullscreen()) {
      // A game can shrink its window geometry on focus loss while a subsurface still fills the output.
      const SurfaceSize size = m_view.role().scheduledSize();
      if (box.width < size.width || box.height < size.height) {
        wlr_box extents{};
        wlr_surface_get_extents(m_view.role().surface(), &extents);
        if (extents.x == box.x && extents.y == box.y && extents.width == size.width && extents.height == size.height) {
          return extents;
        }
      }
      return box;
    }
    if (!m_view.placement().tiled()) {
      return box;
    }
    // A client may ack a configure, render the new size into its buffer, and leave set_window_geometry at the old size
    // (Electron does, permanently). Presenting that stale box would crop the content the client just drew, so trust
    // the pixels: grow the box towards the size this view was configured to, never past what the surface holds.
    const wlr_surface_state& surface = m_view.role().surface()->current;
    box.width = std::max(box.width, std::min(m_view.role().scheduledSize().width, surface.width - box.x));
    box.height = std::max(box.height, std::min(m_view.role().scheduledSize().height, surface.height - box.y));
    return box;
  }

  int WindowPresentation::presentedWidth(const wlr_box& target) const {
    if (presentsCommittedSize()) {
      const int committed = contentBox().width;
      return m_view.placement().tiled() ? std::min(committed, target.width) : committed;
    }
    if (sizeGrabActive()) {
      return target.width;
    }
    if (layoutPresentationOwned()) {
      return m_size.width();
    }
    if (m_view.role().currentFullscreen()
        || m_view.placement().tiled()
        || m_view.floatingSize().sizeRequest().pendingSize()) {
      return target.width;
    }
    return std::min(contentBox().width, target.width);
  }

  void WindowPresentation::track(int width, int height) { m_size.track(width, height); }

  int WindowPresentation::presentedHeight(const wlr_box& target) const {
    if (presentsCommittedSize()) {
      const int committed = contentBox().height;
      return m_view.placement().tiled() ? std::min(committed, target.height) : committed;
    }
    if (sizeGrabActive()) {
      return target.height;
    }
    if (layoutPresentationOwned()) {
      return m_size.height();
    }
    if (m_view.role().currentFullscreen()
        || m_view.placement().tiled()
        || m_view.floatingSize().sizeRequest().pendingSize()) {
      return target.height;
    }
    return std::min(contentBox().height, target.height);
  }

  void WindowPresentation::updateFullscreen(int width, int height, bool centerDrawn, uint32_t endEdges) {
    // Only xdg content: an X11 window's surface offset would disagree with the position its X clients are told.
    const wlr_box drawn =
        (centerDrawn || endEdges != 0) && m_view.role().toplevel() != nullptr ? contentBox() : wlr_box{};
    const bool fullscreen = m_view.role().currentFullscreen();
    wlr_scene_node* surfaceNode = m_view.surfaceNode();
    const wlr_box geometry = fullscreen ? contentBox() : m_view.role().geometry();
    m_size.updateFullscreen(
        fullscreen,
        {.tileWidth = width,
         .tileHeight = height,
         .drawnWidth = drawn.width,
         .drawnHeight = drawn.height,
         .endEdges = endEdges},
        surfaceNode, geometry
    );
    if (m_view.role().xwayland() != nullptr && !fullscreen && surfaceNode != nullptr) {
      wlr_scene_node_set_position(surfaceNode, -geometry.x, -geometry.y);
    }
  }

  uint32_t WindowPresentation::edgeDragEndEdges(const wlr_box& target) {
    if (m_view.role().toplevel() == nullptr || !m_hold.resizesEdge(m_view.ownWorkspace())) {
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

  void WindowPresentation::applyCrop(const wlr_box& content, const wlr_box& surfaceClip) {
    m_size.applyCrop(m_view.contentTree(), m_view.role().surface(), m_view.role().geometry(), content, surfaceClip);
    m_cropActive = true;
#if UMBRIEL_HAS_XWAYLAND
    if (XwaylandRole* xwayland = m_view.role().xwayland()) {
      xwayland->syncShape();
    }
#endif
  }

  void WindowPresentation::resetCrop() {
    m_size.resetCrop(m_view.contentTree(), m_view.role().surface());
    m_cropActive = false;
    // Clear the subsurface clip so the next syncViewPresentation re-applies the resting clip through a real
    // reconfigure: an unchanged clip box early-outs and would leave the animated src/dst behind.
    setClip(nullptr);
  }

  void WindowPresentation::applySize() {
    // A dragged window is out of the layout's hands, so it derives its own
    // presentation instead of going through the workspace below.
    if (m_hold.moves(&m_view)) {
      applyDrag();
      return;
    }
    // Buffer scale + crop is derived in apply() (applyCrop) via sync() below, so the
    // animated size and the presented crop are always applied together instead of fighting over dest_size.
    const int width = m_size.width();
    const int height = m_size.height();
    m_view.chrome().updateBorderGeometry(width, height);
    if (!m_view.role().scheduledFullscreen()) {
      m_view.chrome().updateShadow(width, height);
    }
    m_view.blur().update(width, height);
    sync();
  }

  void WindowPresentation::sync() {
    if (m_hold.moves(&m_view)) {
      applyDrag();
      return;
    }
    if (m_view.attachment().parent() != nullptr) {
      m_view.attachment().parent()->attachment().layoutChildren();
      return;
    }
    if (m_view.ownWorkspace() != nullptr) {
      m_view.ownWorkspace()->projection().sync(&m_view);
    }
  }

  void WindowPresentation::applyDrag() {
    // Clearing a float's region requests its normal size before the client can redraw. Keep the entire frame at that
    // requested size throughout the grab, including commits and stationary pointer frames.
    const auto size = !m_view.placement().tiled() && !sizeAnimating() ? m_view.floatingSize().current()
                                                                      : std::array{m_size.width(), m_size.height()};
    apply({
        .x = m_view.motion().layoutX(),
        .y = m_view.motion().layoutY(),
        .width = size[0],
        .height = size[1],
    });
  }

  void WindowPresentation::finishSizeAnimation() {
    if ((!m_view.role().currentFullscreen() && m_view.placement().tiled())
        || m_view.floatingSize().sizeRequest().pendingSize()) {
      if (!m_layoutMotion) {
        // An opener's last frame may already round to the resting size. track()
        // preserves those fractional dimensions, so explicitly release them at rest.
        m_size.setSize(m_size.width(), m_size.height());
      }
      resetCrop();
      applySize();
      return;
    }
    const wlr_box content = contentBox();
    m_size.setSize(content.width, content.height);
    resetCrop();
    m_view.chrome().updateBorderGeometry();
    m_view.blur().update();
    m_view.chrome().updateShadow();
    sync();
  }

  void WindowPresentation::cancelSizeAnimation() {
    if (!layoutPresentationOwned()) {
      return;
    }
    m_layoutHeld = false;
    if (m_layoutMotion) {
      m_view.ownWorkspace()->releaseMotion(m_view);
      m_layoutMotion = false;
    }
    m_view.fade().dropInset();
    const wlr_box content = contentBox();
    m_size.setRegion(content.width, content.height);
    finishSizeAnimation();
  }

  bool WindowPresentation::sizeAnimating() const {
    return m_size.animating()
        || m_layoutMotion
        || m_view.fade().tiledOpening()
        || m_view.fade().fullscreenOpening()
        || m_view.fade().insetActive();
  }

  void WindowPresentation::leaveTile() {
    m_tiledSizeRequest.reset();
    m_tiledBox = {};
  }

  void WindowPresentation::windowUnmapped() {
    leaveTile();
    m_layoutHeld = false;
    m_size.setBackdropEnabled(false);
  }

  void WindowPresentation::notifyOverview() const {
    if (m_overview.active()) {
      m_overview.onViewPresentationChanged(&m_view);
    }
  }

  bool WindowPresentation::tick(double nowMsec) {
    ViewMotion& motion = m_view.motion();
    const DesktopOutput* output = m_view.currentOutput();
    const ViewMotion::Grid grid = motion.grid(output);
    ViewMotion::SizeOrigins origins = motion.alignTo(grid);

    // Disable sibling size animations during a tiled resize, so they do not
    // trail the pointer while clients acknowledge successive configures.
    if (m_hold.resizes(m_view.ownWorkspace()) && sizeAnimating()) {
      cancelSizeAnimation();
    }

    if (motion.tick(nowMsec, grid)) {
      // Clips are derived from the node's current position; refresh them as the
      // node moves or partial-visibility trims land displaced.
      sync();
      notifyOverview();
    }
    motion.settleOrigins(grid, origins);

    ViewPresentation::PixelGrid pixels{.pixelsPerUnit = grid.pixelsPerUnit, .x = origins.x, .y = origins.y};
    if (output != nullptr && m_view.role().scheduledFullscreen()) {
      const wlr_box outputBox = output->layoutBox();
      if (m_size.targeting(outputBox.width, outputBox.height)) {
        int width = 0;
        int height = 0;
        wlr_output_transformed_resolution(output->wlr(), &width, &height);
        // Only a fullscreen endpoint at this output's origin owns its exact last pixel.
        if (motion.targetX() == grid.originX) {
          pixels.targetWidthPixels = width;
        }
        if (motion.targetY() == grid.originY) {
          pixels.targetHeightPixels = height;
        }
      }
    }

    bool active = motion.animating();
    if (m_size.tick(nowMsec, pixels)) {
      applySize();
      notifyOverview();
      if (sizeAnimating()) {
        active = true;
      } else if (!m_hold.moves(&m_view)) {
        // A drag keeps the size it retargeted to: settling on committed
        // geometry here would snap the window back until the client acks.
        finishSizeAnimation();
      }
    }
    return active;
  }

  bool WindowPresentation::sizeGrabActive() const { return m_hold.moves(&m_view) || sizeGrabTracksPointer(); }

  bool WindowPresentation::sizeGrabTracksPointer() const {
    return (m_hold.resizes(&m_view) || m_hold.resizes(m_view.ownWorkspace()));
  }

  bool WindowPresentation::presentsCommittedSize() const {
    return sizeGrabTracksPointer() || m_view.floatingSize().pointerSettling();
  }

  void WindowPresentation::beginResizeAnimation(int width, int height, bool allowFullscreen) {
    const Overview& overview = m_overview;
    const bool presentedInOverview = overview.active() && m_view.ownWorkspace() != nullptr;
    if (!m_view.mapped()
        || (!m_view.ownWorkspaceShown() && !presentedInOverview)
        || (m_view.ownWorkspace() == nullptr && !allowFullscreen)
        || (!allowFullscreen && (m_view.role().scheduledFullscreen() || m_view.role().currentFullscreen()))
        || width <= 0
        || height <= 0) {
      return;
    }
    // Nothing presented yet (first map): the fade-in covers the appear.
    if (m_size.width() <= 0 || m_size.height() <= 0) {
      return;
    }
    if (sizeGrabTracksPointer() || (!m_size.animating() && width == m_size.width() && height == m_size.height())) {
      return;
    }
    if (m_size.targeting(width, height)) {
      return;
    }
    const auto& animation = config().animation;
    const auto& resize = ruledWindowsResize(m_view.rules().resolved());
    if (!animation.enabled || !resize.enabled) {
      m_size.setSize(width, height);
      m_size.setRegion(width, height);
      applySize();
      return;
    }
    m_size.animateTo(width, height, resize.durationMs, resize.curve);
    m_view.effectBindings().beginResizeCrossfade();
    m_view.effectBindings().sync();
    m_view.scheduleFrame();
  }

  void WindowPresentation::presentTiledBox(const wlr_box& box) { presentTiledBox(fractionalBox(box)); }

  void
  WindowPresentation::presentTiledBox(const wlr_fbox& box, std::optional<int> anchorX, std::optional<int> anchorY) {
    m_tiledBox = box;
    presentBox(box, anchorX, anchorY);
  }

  void WindowPresentation::placeBox(const wlr_box& box) { placeBox(fractionalBox(box)); }

  void WindowPresentation::placeBox(const wlr_fbox& box, std::optional<int> anchorX, std::optional<int> anchorY) {
    const wlr_fbox presented = m_view.fade().insetBox(box);
    m_view.motion().setScenePosition(
        presented.x, presented.y, presented.width == box.width ? anchorX : std::nullopt,
        presented.height == box.height ? anchorY : std::nullopt
    );
    m_size.setSize(presented.width, presented.height);
  }

  void WindowPresentation::presentBox(const wlr_box& box) { presentBox(fractionalBox(box)); }

  void WindowPresentation::presentBox(const wlr_fbox& box, std::optional<int> anchorX, std::optional<int> anchorY) {
    if ((m_view.fade().tiledOpening() || m_view.fade().fullscreenOpening() || m_view.fade().floatingOpening())
        && m_size.animating()) {
      // windows_in owns lifecycle composition. A resize tween started by the admitting arrange would otherwise win
      // shader selection and apply a second windows_move over the workspace-owned logical presentation.
      m_size.setRegion(m_size.width(), m_size.height());
    }
    placeBox(box, anchorX, anchorY);
    applySize();
    notifyOverview();
    m_view.effectBindings().sync();
  }

  void WindowPresentation::beginLayoutMotion(float direction) {
    // The motion owns the presented size from here; a size tween still running would overwrite it on its next tick.
    m_size.setRegion(m_size.width(), m_size.height());
    m_layoutHeld = false;
    m_layoutMotion = true;
    m_layoutMotionDirection = direction;
  }

  void WindowPresentation::requestTiledSize(int width, int height) {
    const wlr_box content = contentBox();
    const wlr_surface* surface = m_view.role().surface();
    m_tiledSizeRequest = TiledSizeRequest{
        .serial = m_view.role().configureSize(width, height),
        .width = width,
        .height = height,
        .base = {.width = content.width, .height = content.height},
        .baseBuffer = surface != nullptr
            ? SurfaceSize{.width = surface->current.width, .height = surface->current.height}
            : SurfaceSize{},
    };
  }

  bool WindowPresentation::settleTiledSizeRequest() {
    if (!m_tiledSizeRequest) {
      return true;
    }
    const TiledSizeRequest& request = *m_tiledSizeRequest;
    if (!m_view.role().configureSettled(request.serial)) {
      return false;
    }
    const wlr_box content = contentBox();
    const bool exact = content.width == request.width && content.height == request.height;
    // A client may settle on a size of its own inside the request (cell-sized terminals, resize increments, rounding).
    const bool changed = content.width != request.base.width || content.height != request.base.height;
    // A new window geometry over the buffer drawn for the old size is not a redraw.
    const wlr_surface* surface = m_view.role().surface();
    const bool unchanged = request.width == request.base.width && request.height == request.base.height;
    const bool redrawn = unchanged
        || surface == nullptr
        || surface->current.width != request.baseBuffer.width
        || surface->current.height != request.baseBuffer.height;
    if (!redrawn || (!exact && !changed)) {
      return false;
    }
    m_tiledSizeRequest.reset();
    if (m_layoutHeld) {
      m_layoutHeld = false;
      resetCrop();
    }
    return true;
  }

  void WindowPresentation::completeLayoutMotion(const wlr_box& target) {
    if (!m_layoutMotion && !m_layoutHeld) {
      return;
    }
    m_layoutMotion = false;
    m_layoutHeld = !settleTiledSizeRequest();
    presentTiledBox(target);
    if (!m_layoutHeld) {
      finishSizeAnimation();
    }
    m_view.effectBindings().sync();
  }

  void WindowPresentation::endLayoutMotion() {
    if (!m_layoutMotion && !m_layoutHeld) {
      return;
    }
    m_layoutMotion = false;
    m_layoutHeld = false;
    m_view.effectBindings().dropResizeCrossfade();
    if (m_view.fade().tiledOpening() && m_view.ownWorkspace() != nullptr) {
      presentTiledBox(m_view.ownWorkspace()->projection().tiledBox(&m_view));
    } else {
      m_view.fade().dropInset();
      finishSizeAnimation();
    }
    // Clears the windows_move and windows_resize effects on the frame the motion ends.
    m_view.effectBindings().sync();
  }

  void WindowPresentation::setClip(const wlr_box* clip) {
    // Clip only the toplevel subsurface tree. Calling set_clip on the xdg root also stamps that clip onto popup
    // children (wrong coords → cut-off menus), and clearing clip on border/popup trees asserts when they have no
    // subsurface tree.
    if (wlr_scene_node* surfaceNode = m_view.surfaceNode()) {
      wlr_scene_subsurface_tree_set_clip(surfaceNode, clip);
    } else if (clip == nullptr) {
      wlr_scene_subsurface_tree_set_clip(&m_view.contentTree()->node, nullptr);
    }
    // Fullscreen policy can change the compositor multiplier even when the clip stays the same.
    m_view.opacity().apply();
#if UMBRIEL_HAS_XWAYLAND
    if (XwaylandRole* xwayland = m_view.role().xwayland()) {
      xwayland->syncShape();
    }
#endif
  }

  void WindowPresentation::resetClip() {
    // Fullscreen must not keep a copied tile clip (that freezes usable-area size and leaves a bar-sized gap). Use
    // scheduled (not current): on leave, scheduled clears immediately while current lags until the client acks.
    const bool fullscreen = m_view.role().scheduledFullscreen();
    const wlr_box content = contentBox();
    syncCaptureClip();
    track(content.width, content.height);
    if (!fullscreen && !m_view.placement().tiled()) {
      m_view.floatingSize().syncSurfaceClip();
      m_view.chrome().applyCornerRadius();
      m_view.chrome().updateBorderGeometry();
      return;
    }
    const wlr_box* clip = (!fullscreen && m_view.placement().tiled()) ? &content : nullptr;
    setClip(clip);
    m_view.chrome().applyCornerRadius();
    m_view.chrome().updateBorderGeometry();
    m_view.blur().update();
    m_view.chrome().updateShadow();
  }

  void WindowPresentation::apply(const wlr_box& target) {
    const bool committedSize = presentsCommittedSize();
    // Only a running size animation scales the buffer. At rest, and while a layout motion only moves the window, a
    // tile's buffer is drawn 1:1, centered in the tile when it is smaller.
    const bool layoutWaiting =
        m_layoutMotion && m_view.ownWorkspace() != nullptr && m_view.ownWorkspace()->reflow().waiting();
    const bool layoutResizing = m_layoutMotion
        && m_view.ownWorkspace() != nullptr
        && (layoutWaiting || m_view.ownWorkspace()->reflow().resizing());
    const bool stretch =
        !committedSize && (m_size.animating() || layoutResizing || m_view.fade().insetActive() || sizeGrabActive());
    const wlr_box geometry = m_view.role().geometry();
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
    if (m_view.role().currentFullscreen()) {
      updateFullscreen(target.width, target.height);
    } else {
      updateFullscreen(
          content.width, content.height, m_view.placement().tiled() && !stretch && !committedSize, endEdges
      );
    }
    if (m_view.role().currentFullscreen()) {
      // The backdrop is the window's own letterbox, so it follows the presented box rather than the tile: a window
      // scaling into or out of fullscreen carries its surround instead of sitting in an output-wide one. The output's
      // clipped root scissors whatever hangs over a shared edge.
      m_size.setBackdropBox(0, 0, content.width, content.height);
    }
    m_box = content;
    track(content.width, content.height);

    // The presented box in surface coordinates. The fullscreen offsets center a buffer that does not match the tile.
    // Popup children stay unclipped in setClip so context menus can extend past the window edge.
    const wlr_box surfaceClip{
        .x = geometry.x - m_size.offsetX(),
        .y = geometry.y - m_size.offsetY(),
        .width = content.width,
        .height = content.height,
    };
    if (!stretch && m_cropActive) {
      // The clip below crops 1:1, but an unchanged clip box would keep the scaled crop programmed before.
      resetCrop();
    }
    setClip(&surfaceClip);
    if (stretch) {
      // The scene clip crops 1:1. Position and scale the buffers before deriving their node-relative corner boxes.
      applyCrop(content, surfaceClip);
    }
    m_view.chrome().applyCornerRadius();
    m_view.chrome().updateBorderGeometry(content.width, content.height);
    m_view.chrome().updateShadow();
    m_view.blur().update(content.width, content.height);
    m_view.attachment().syncModalShade();
    m_view.attachment().layoutChildren();
    m_view.motion().syncFractional();
  }

  void WindowPresentation::syncFullscreenOpaque() { m_size.setFullscreenOpaque(m_view.opacity().fullscreenOpaque()); }

  void WindowPresentation::syncCaptureClip() {
    // Same bounds as on-screen presentation, so a stale window geometry does not crop the capture. Client subsurfaces
    // stay visible and buffer content outside the window is excluded; window-owned popups are separate children.
    m_view.capture().setClip(contentBox());
  }

} // namespace umbriel
