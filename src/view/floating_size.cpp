#include "view/floating_size.h"

#include "config/config.h"
#include "view/pointer_hold.h"
#include "view/size_hints.h"
#include "view/view.h"
#include "wlr.h"
#include "workspace/workspace.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>

namespace umbriel {

  FloatingSize::FloatingSize(View& view, const PointerHold& hold) : m_view(view), m_hold(hold) {}

  std::array<int, 2> FloatingSize::ruleSize(const ResolvedWindowRule& rule, const wlr_box& usable) const {
    const SizeHints hints = m_view.role().sizeHints();
    const int border = rule.borderWidth.value_or(config().appearance.borderWidth)
        + rule.outerBorderWidth.value_or(config().appearance.outerBorderWidth);
    const int bar = m_view.chrome().ruledTitleBarHeight(rule);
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

  void FloatingSize::request(int width, int height) {
    if (m_request.pendingSize() == std::optional{std::array{width, height}}) {
      return;
    }
    clearPointerSettling();
    m_request.setPendingSize(width, height);

    // Replace queued pointer targets without flooding a client retaining its buffer.
    if (m_configure && m_configure->throttled) {
      return;
    }
    send(width, height);
  }

  void FloatingSize::send(int width, int height) {
    const wlr_box content = m_view.presentation().contentBox();
    const wlr_surface* surface = m_view.role().surface();
    const bool pointerResize = !m_view.placement().tiled() && m_hold.resizes(&m_view);
    m_xwaylandResizeConfigurePending = pointerResize && m_view.role().xwayland() != nullptr;
    const uint32_t serial = m_view.role().configureSize(width, height);
    m_request.recordSizeRequest(width, height, serial);
    m_configure = FloatingSizeConfigure{
        .size = {width, height},
        .base = {content.width, content.height},
        .serial = serial,
        .surfaceSeq = surface != nullptr ? surface->current.seq : 0,
        .supplied = false,
        .throttled = pointerResize && (width != content.width || height != content.height),
    };
  }

  void FloatingSize::commit() {
    if (!m_configure || !m_view.role().configureSettled(m_configure->serial)) {
      return;
    }
    FloatingSizeConfigure& sent = *m_configure;
    const wlr_surface* surface = m_view.role().surface();
    if (m_view.role().toplevel() != nullptr
        && surface != nullptr
        && surface->current.seq != sent.surfaceSeq
        && (surface->current.committed & WLR_SURFACE_STATE_BUFFER) != 0
        && surface->buffer != nullptr) {
      // A same-sized buffer answers a constrained resize only after an acknowledged configure serial. Xwayland can
      // still commit buffers at the old size while its new X pixmap is being created.
      sent.supplied = true;
    }
    const wlr_box content = m_view.presentation().contentBox();
    if (!sent.throttled || !floatingSizeResponseUsable({content.width, content.height}, sent.base, sent.supplied)) {
      return;
    }
    sent.throttled = false;
    if (const auto pending = m_request.pendingSize(); pending && *pending != sent.size) {
      send((*pending)[0], (*pending)[1]);
    } else {
      m_view.role().placementChanged();
    }
  }

  void FloatingSize::clearRequest() {
    m_request.clearSizeRequest();
    m_configure.reset();
    m_xwaylandResizeConfigurePending = false;
    clearPointerSettling();
  }

  std::array<int, 2> FloatingSize::current() const {
    if (const auto& pending = m_request.pendingSize()) {
      return *pending;
    }
    const wlr_box geo = m_view.role().geometry();
    return {geo.width, geo.height};
  }

  std::array<int, 2> FloatingSize::restoreSize() const {
    if (m_view.floatingGeometry().memory().size()) {
      return *m_view.floatingGeometry().memory().size();
    }
    // First-time floats prefer the last acked or scheduled configure size,
    // then fall back to the layout target and committed geometry.
    int width = m_view.role().currentSize().width;
    int height = m_view.role().currentSize().height;
    if (width <= 0 || height <= 0) {
      width = m_view.role().scheduledSize().width;
      height = m_view.role().scheduledSize().height;
    }
    if ((width <= 0 || height <= 0) && m_view.ownWorkspace() != nullptr) {
      const wlr_box target = m_view.ownWorkspace()->layout().targetBox(&m_view);
      if (target.width > 0 && target.height > 0) {
        const SizeHints hints = m_view.role().sizeHints();
        width = clampWidth(target.width, hints);
        height = clampHeight(target.height, hints);
      }
    }
    if (width <= 0 || height <= 0) {
      const wlr_box geo = m_view.role().geometry();
      width = geo.width;
      height = geo.height;
    }
    return {width, height};
  }

  void FloatingSize::beginResize(uint32_t edges, FloatingResizeMode mode) {
    m_view.fade().releaseOpening(false, true);
    m_view.region().forget(true);
    m_view.motion().cancel();
    // The grab shows the client's frame as drawn, so a size animation in flight ends at the committed size.
    const wlr_box content = m_view.presentation().contentBox();
    m_view.presentation().size().setRegion(content.width, content.height);
    const wlr_box box{m_view.motion().layoutX(), m_view.motion().layoutY(), content.width, content.height};
    m_request.beginResize(box, edges, mode);
    resize(box.width, box.height);
    m_view.presentation().sync();
  }

  void FloatingSize::resize(int width, int height) {
    // Only the request follows the pointer: the frame, position included, follows the client's commits.
    m_deferXwaylandConfigure = true;
    request(width, height);
    m_deferXwaylandConfigure = false;
    m_view.role().placementChanged();
  }

  void FloatingSize::anchorResize(const wlr_box& anchor, uint32_t edges) { m_request.beginResize(anchor, edges); }

  bool FloatingSize::takeConfigureDue() {
    // Pointer motion queues size requests: they go out with the frame, or once the client answered the last one.
    if (m_deferXwaylandConfigure || (m_configure && m_configure->throttled && !m_xwaylandResizeConfigurePending)) {
      return false;
    }
    m_xwaylandResizeConfigurePending = false;
    return true;
  }

  void FloatingSize::clearPointerSettling() {
    if (!m_pointerSettling) {
      return;
    }
    m_pointerSettling = false;
    if (!m_view.presentation().sizeGrabTracksPointer()) {
      m_view.drag().releaseResize();
    }
  }

  void FloatingSize::finishResize() {
    const bool pointerResize = m_view.presentation().sizeGrabTracksPointer();
    m_request.endResize();
    const auto pending = m_request.pendingSize();
    const bool queued = m_configure && m_configure->throttled && pending && *pending != m_configure->size;
    if (m_configure) {
      m_configure->throttled = false;
    }
    if (m_view.mapped() && queued) {
      // A client may redraw only after release. Flush the final target once.
      send((*pending)[0], (*pending)[1]);
      m_configure->throttled = false;
    }
    if (m_view.mapped()) {
      m_view.role().placementChanged();
    }
    m_xwaylandResizeConfigurePending = false;
    m_pointerSettling = pointerResize && m_configure.has_value();
  }

  void FloatingSize::syncResizePosition() {
    // An attached dialog resizes around its centre, which its parent's layout keeps.
    if (!m_request.anchor() || m_view.attachment().attached()) {
      return;
    }
    const bool committed = m_view.presentation().presentsCommittedSize();
    if (!committed
        && (m_view.presentation().sizeGrabActive()
            || m_view.presentation().sizeAnimating()
            || m_view.motion().posX().animating()
            || m_view.motion().posY().animating())) {
      // Client commits cannot reposition a move grab or retarget an animated trajectory.
      return;
    }
    // Anchor the size the client drew, even when it differs from the request.
    const wlr_box drawn = m_view.presentation().contentBox();
    const auto [width, height] = committed ? std::array{drawn.width, drawn.height} : current();
    const FloatingPoint content =
        anchoredContentOrigin(*m_request.anchor(), m_request.edges(), {0, 0, width, height}, m_request.resizeMode());
    m_view.motion().setPosition(content.x, content.y);
  }

  void FloatingSize::adoptClientSize() {
    if (m_view.placement().tiled()
        || !m_view.mapped()
        || m_view.role().scheduledFullscreen()
        || m_view.role().scheduledMaximized()
        || m_view.region().current()
        || m_view.presentation().sizeGrabTracksPointer()) {
      return;
    }
    const auto requested = m_request.pendingSize();
    const auto anchor = m_request.anchor();
    const uint32_t edges = m_request.edges();
    const FloatingResizeMode mode = m_request.resizeMode();
    if (!retireRequest()) {
      return;
    }
    const wlr_box geo = m_view.role().geometry();
    if (geo.width <= 0 || geo.height <= 0) {
      return;
    }
    // An opener's inset already scales from the size its client draws.
    if (!m_view.fade().opening() && requested && (geo.width != (*requested)[0] || geo.height != (*requested)[1])) {
      m_view.presentation().beginResizeAnimation(geo.width, geo.height);
      if (anchor && !m_view.attachment().attached()) {
        const FloatingPoint origin = anchoredContentOrigin(*anchor, edges, geo, mode);
        m_view.motion().animateTo(origin.x, origin.y);
      }
    }
    if (m_view.role().scheduledSize().width != geo.width || m_view.role().scheduledSize().height != geo.height) {
      // Once the latest compositor size request is committed, a floating
      // client owns its size. Direct assignment avoids an echo configure.
      m_view.role().adoptScheduledSize(geo.width, geo.height);
      const wlr_box usable = m_view.floatingGeometry().usableArea();
      if (!requested
          && m_view.ownWorkspace() != nullptr
          && m_view.ownWorkspace()->layoutMode() == LayoutMode::Stacking
          && !m_view.floatingGeometry().memory().restoredOrigin(usable)
          && m_view.attachment().transientParent() == nullptr) {
        m_view.floatingGeometry().place();
      } else {
        m_view.floatingGeometry().clampPosition();
      }
    }
  }

  void FloatingSize::syncSurfaceClip() {
    if (m_view.placement().tiled() || m_view.role().scheduledFullscreen()) {
      return;
    }
    const wlr_box geo = m_view.role().geometry();
    int width = m_view.role().scheduledSize().width;
    int height = m_view.role().scheduledSize().height;
    if (width <= 0) {
      width = m_view.role().currentSize().width;
    }
    if (height <= 0) {
      height = m_view.role().currentSize().height;
    }
    // Electron often keeps a wide buffer while tiled; without a clip, toggling float
    // would suddenly show the full surface.
    if (width > 0 && height > 0 && (geo.width > width || geo.height > height)) {
      const wlr_box clip{geo.x, geo.y, std::min(geo.width, width), std::min(geo.height, height)};
      m_view.presentation().setClip(&clip);
    } else {
      m_view.presentation().setClip(nullptr);
    }
    m_view.blur().update();
    m_view.chrome().updateShadow();
  }

  bool FloatingSize::retireRequest() {
    if (!m_configure) {
      return true;
    }
    const FloatingSizeConfigure& sent = *m_configure;
    const wlr_box content = m_view.presentation().contentBox();
    const uint32_t serial = m_view.role().committedSerial();
    if (!sent.settled(
            serial, m_request.pendingSize(), {content.width, content.height},
            m_view.presentation().sizeGrabTracksPointer()
        )) {
      return false;
    }
    const bool settled = m_request.retireSizeRequestIfSettled(sent.serial);
    if (settled) {
      const bool pointerResizeSettled = m_pointerSettling;
      m_configure.reset();
      m_pointerSettling = false;
      if (pointerResizeSettled) {
        m_view.drag().endResizePhysics();
      }
      m_view.presentation().resetCrop();
    }
    return settled;
  }

} // namespace umbriel
