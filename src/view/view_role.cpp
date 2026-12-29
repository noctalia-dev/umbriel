#include "config/config.h"
#include "output/output.h"
#include "overview/overview.h"
#include "scene/surface_shape.h"
#include "server/server.h"
#include "view/floating.h"
#include "view/size_hints.h"
#include "view/view.h"
#include "wlr.h"
#include "xwayland/xwayland.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <limits>
#include <unistd.h>

// Every branch between the xdg-shell and the X11 role of a View lives here.

namespace umbriel {

  wlr_surface* View::rootSurface() const {
    return m_toplevel != nullptr ? m_toplevel->base->surface : m_xsurface->surface;
  }

  const char* View::title() const { return m_toplevel != nullptr ? m_toplevel->title : m_xsurface->title; }

  const char* View::appId() const { return m_toplevel != nullptr ? m_toplevel->app_id : m_xsurface->class_; }

  bool View::scheduledFullscreen() const {
    return m_toplevel != nullptr ? m_toplevel->scheduled.fullscreen && !m_windowedFullscreen : m_xState.fullscreen;
  }

  bool View::currentFullscreen() const {
    return m_toplevel != nullptr
        ? m_toplevel->current.fullscreen && !m_windowedFullscreen && !m_windowedFullscreenExitSerial
        : m_xState.fullscreen;
  }

  bool View::scheduledMaximized() const {
    return m_toplevel != nullptr ? m_toplevel->scheduled.maximized : m_xState.maximized;
  }

  bool View::currentMaximized() const {
    return m_toplevel != nullptr ? m_toplevel->current.maximized : m_xState.maximized;
  }

  bool View::scheduledActivated() const {
    return m_toplevel != nullptr ? m_toplevel->scheduled.activated : m_xState.activated;
  }

  bool View::acceptsKeyboardFocus() const {
    if (m_xsurface == nullptr) {
      return true;
    }
    // A plain NoInput top-level (xeyes, xclock) still takes focus so keybinds can manage it; a typed NoInput overlay,
    // such as Steam's on-screen keyboard, must not take the seat from the window it types into.
    const bool plainTopLevel = m_xsurface->parent == nullptr
        && (m_xsurface->window_type_len == 0
            || wlr_xwayland_surface_has_window_type(m_xsurface, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_NORMAL));
    return (wlr_xwayland_surface_icccm_input_model(m_xsurface) != WLR_ICCCM_INPUT_MODEL_NONE || plainTopLevel)
        && !passiveXwaylandUtility();
  }

  bool View::passiveXwaylandUtility() const {
    return m_xsurface != nullptr
        && m_xsurface->parent != nullptr
        && wlr_xwayland_surface_has_window_type(m_xsurface, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_UTILITY)
        && m_xsurface->hints != nullptr
        && (m_xsurface->hints->flags & XCB_ICCCM_WM_HINT_INPUT) != 0
        && m_xsurface->hints->input == 0;
  }

  bool View::positionedXwaylandUtility() const {
    if (m_xsurface == nullptr
        || m_xsurface->parent == nullptr
        || m_xsurface->modal
        || !acceptsKeyboardFocus()
        || wlr_xwayland_surface_has_window_type(m_xsurface, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_DIALOG)
        || !(
            wlr_xwayland_surface_has_window_type(m_xsurface, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_UTILITY)
            || wlr_xwayland_surface_has_window_type(m_xsurface, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_TOOLBAR)
        )) {
      return false;
    }
    // Qt uses its unmapped group leader as the transient parent of standalone tools.
    const auto* wmHints = m_xsurface->hints;
    if (wmHints != nullptr
        && (wmHints->flags & XCB_ICCCM_WM_HINT_WINDOW_GROUP) != 0
        && wmHints->window_group == m_xsurface->parent->window_id
        && shellParent() == nullptr) {
      return false;
    }
    // Movable palettes also use UTILITY. Only the client-positioned, fixed-size tools follow their owner.
    const auto* hints = m_xsurface->size_hints;
    constexpr auto fixed = XCB_ICCCM_SIZE_HINT_P_MIN_SIZE | XCB_ICCCM_SIZE_HINT_P_MAX_SIZE;
    return hints != nullptr
        && (hints->flags & (XCB_ICCCM_SIZE_HINT_US_POSITION | XCB_ICCCM_SIZE_HINT_P_POSITION)) != 0
        && (hints->flags & fixed) == fixed
        && hints->min_width > 0
        && hints->min_width == hints->max_width
        && hints->min_height > 0
        && hints->min_height == hints->max_height;
  }

  void View::updateUtilityOffset(const wlr_xwayland_surface_configure_event* request) {
    const auto* owner = m_xsurface->parent;
    if (owner == nullptr) {
      return;
    }
    // Both coordinates are in the X screen the client sees, even when the owner is mid-scroll or not yet mapped.
    const View* parent = shellParent();
    const XwaylandRegion region =
        parent != nullptr ? parent->xwaylandRegion() : m_server->xwayland()->outputs().regionAtX(owner->x, owner->y);
    // A coordinate saturated at the X11 limit no longer gives us a reliable delta.
    if (request == nullptr
        || ((request->mask & XCB_CONFIG_WINDOW_X) != 0 && owner->x != INT16_MIN && owner->x != INT16_MAX)) {
      m_xUtilityOffset.x = region.toLayoutWidth((request != nullptr ? request->x : m_xsurface->x) - owner->x);
    }
    if (request == nullptr
        || ((request->mask & XCB_CONFIG_WINDOW_Y) != 0 && owner->y != INT16_MIN && owner->y != INT16_MAX)) {
      m_xUtilityOffset.y = region.toLayoutHeight((request != nullptr ? request->y : m_xsurface->y) - owner->y);
    }
  }

  void View::setActivatedState(bool activated) {
    if (m_toplevel != nullptr) {
      wlr_xdg_toplevel_set_activated(m_toplevel, activated);
      return;
    }
    m_xState.activated = activated;
    if (activated) {
      // An ignored WM_CHANGE_STATE request can leave Wine waiting for a WM_STATE reply even though wlroots never
      // marked the surface minimized. Reassert NormalState on activation so the client can complete its restore.
      wlr_xwayland_surface_set_minimized(m_xsurface, false);
    }
    m_server->xwayland()->activateSurface(m_xsurface, activated);
  }

  void View::reclaimXwaylandFocus() {
    if (m_xsurface != nullptr) {
      m_server->xwayland()->activateSurface(m_xsurface, true);
    }
  }

  void View::setSuspendedState(bool suspended) {
    // X11 has no such state: minimizing would tell the client it was iconified, which is not what a hidden window is.
    // An xdg client bound below version 6 never sees it either, so it keeps the background frame callbacks instead.
    if (m_toplevel == nullptr
        || !m_toplevel->base->initialized
        || wl_resource_get_version(m_toplevel->resource) < XDG_TOPLEVEL_STATE_SUSPENDED_SINCE_VERSION
        || m_toplevel->scheduled.suspended == suspended) {
      return;
    }
    wlr_xdg_toplevel_set_suspended(m_toplevel, suspended);
  }

  bool View::suspended() const { return m_toplevel != nullptr && m_toplevel->scheduled.suspended; }

  bool View::presented() const {
    if (m_sceneTree == nullptr) {
      return false;
    }
    int x = 0;
    int y = 0;
    return wlr_scene_node_coords(&m_sceneTree->node, &x, &y);
  }

  void View::syncSuspendedState() {
    // A tiled opener waits hidden only until the arrange that places it, so it is about to show, not hidden.
    if (!m_mapped || m_tiledOpeningDeferred) {
      return;
    }
    setSuspendedState(!presented() && !m_server->viewRenderedOffscreen(*this));
  }

  void View::setFullscreenState(bool fullscreen) {
    // The IPC window listing reports the scheduled state.
    m_server->scheduleIpcWindowsEvent();
    const bool windowedExit = !fullscreen && (m_windowedFullscreen || m_windowedFullscreenExitSerial);
    m_windowedFullscreen = false;
    m_windowedFullscreenExitSerial.reset();
    if (m_toplevel != nullptr) {
      const uint32_t serial = wlr_xdg_toplevel_set_fullscreen(m_toplevel, fullscreen);
      if (windowedExit) {
        m_windowedFullscreenExitSerial = serial;
      }
    } else {
      m_xState.fullscreen = fullscreen;
      m_xFullscreenSize.reset();
      wlr_xwayland_surface_set_fullscreen(m_xsurface, fullscreen);
    }
    syncSsdFrame();
  }

  void View::sendClientFullscreen(bool fullscreen) {
    // Only the client's view of the state: m_xState.fullscreen stays the compositor's.
    m_server->scheduleIpcWindowsEvent();
    if (m_toplevel != nullptr) {
      wlr_xdg_toplevel_set_fullscreen(m_toplevel, fullscreen);
    } else {
      wlr_xwayland_surface_set_fullscreen(m_xsurface, fullscreen);
    }
  }

  void View::setMaximizedState(bool maximized) {
    m_server->scheduleIpcWindowsEvent();
    if (m_toplevel != nullptr) {
      wlr_xdg_toplevel_set_maximized(m_toplevel, maximized);
    } else {
      m_xState.maximized = maximized;
      wlr_xwayland_surface_set_maximized(m_xsurface, maximized, maximized);
    }
    syncSsdFrame();
    refreshStateRuleEffects();
  }

  void View::requestClose() {
    if (m_toplevel != nullptr) {
      wlr_xdg_toplevel_send_close(m_toplevel);
    } else {
      wlr_xwayland_surface_close(m_xsurface);
    }
  }

  std::expected<void, std::string> View::killClient() {
    if (m_xsurface != nullptr) {
      Xwayland* xwayland = m_server->xwayland();
      if (xwayland == nullptr || !xwayland->killClient(m_xsurface)) {
        return std::unexpected("failed to kill X11 client");
      }
      return {};
    }
    const pid_t clientPid = pid();
    // Nonpositive PIDs signal process groups rather than an individual client.
    if (clientPid <= 1 || clientPid == getpid()) {
      return std::unexpected("window has no killable client process");
    }
    if (kill(clientPid, SIGKILL) != 0) {
      return std::unexpected(std::string("failed to kill window process: ") + std::strerror(errno));
    }
    return {};
  }

  wlr_box View::geometryBox() const {
    if (m_toplevel != nullptr) {
      return m_toplevel->base->geometry;
    }
    const wlr_surface* surface = m_xsurface->surface;
    if (surface == nullptr) {
      return {};
    }
    const XwaylandFrameExtents extents = xwaylandFrameExtents(currentFullscreen() || m_windowedFullscreen);
    const XwaylandBox content = contentBoxFromSurface(surface->current.width, surface->current.height, extents);
    return {
        .x = xToLayoutLength(content.x),
        .y = xToLayoutLength(content.y),
        .width = xToLayoutLength(content.width),
        .height = xToLayoutLength(content.height),
    };
  }

  SizeHints View::sizeHints() const {
    if (m_toplevel != nullptr) {
      return xdgSizeHints(m_toplevel);
    }
    SizeHints hints = x11SizeHints(m_xsurface->size_hints);
    const XwaylandFrameExtents extents = xwaylandFrameExtents(scheduledFullscreen() || m_windowedFullscreen);
    const auto contentHint = [this](int hint, int64_t margin) {
      if (hint == 0) {
        return 0;
      }
      return std::max(1, xToLayoutLength(static_cast<int>(std::max<int64_t>(0, int64_t{hint} - margin))));
    };
    const int64_t horizontal = int64_t{extents.left} + extents.right;
    const int64_t vertical = int64_t{extents.top} + extents.bottom;
    hints.minWidth = contentHint(hints.minWidth, horizontal);
    hints.minHeight = contentHint(hints.minHeight, vertical);
    hints.maxWidth = contentHint(hints.maxWidth, horizontal);
    hints.maxHeight = contentHint(hints.maxHeight, vertical);
    return hints;
  }

  View::ClientSize View::scheduledSize() const {
    if (m_toplevel != nullptr) {
      return {.width = m_toplevel->scheduled.width, .height = m_toplevel->scheduled.height};
    }
    return m_xScheduled;
  }

  View::ClientSize View::currentSize() const {
    if (m_toplevel != nullptr) {
      return {.width = m_toplevel->current.width, .height = m_toplevel->current.height};
    }
    const wlr_box geometry = geometryBox();
    return {.width = geometry.width, .height = geometry.height};
  }

  void View::forEachSurface(SurfaceIterator iterator, void* data) const {
    if (m_toplevel != nullptr) {
      wlr_xdg_surface_for_each_surface(m_toplevel->base, iterator, data);
    } else if (m_xsurface->surface != nullptr) {
      wlr_surface_for_each_surface(m_xsurface->surface, iterator, data);
    }
  }

  void View::forEachPopupSurface(SurfaceIterator iterator, void* data) const {
    if (m_toplevel != nullptr) {
      wlr_xdg_surface_for_each_popup_surface(m_toplevel->base, iterator, data);
    }
  }

  bool View::requestedFullscreen() const {
    return m_toplevel != nullptr ? m_toplevel->requested.fullscreen : m_xsurface->fullscreen;
  }

  bool View::requestedMaximized() const {
    if (m_toplevel != nullptr) {
      return m_toplevel->requested.maximized;
    }
    return m_xsurface->maximized_vert && m_xsurface->maximized_horz;
  }

  uint32_t View::configureSize(int width, int height) {
    if (m_toplevel != nullptr) {
      return wlr_xdg_toplevel_set_size(m_toplevel, width, height);
    }
    sendXwaylandConfigure(width, height);
    return 0;
  }

  void View::adoptScheduledSize(int width, int height) {
    if (m_toplevel != nullptr) {
      m_toplevel->scheduled.width = width;
      m_toplevel->scheduled.height = height;
      return;
    }
    // The X window already has this size, so there is nothing to send.
    m_xScheduled = {.width = width, .height = height};
    m_xConfigured.width = m_xsurface->width;
    m_xConfigured.height = m_xsurface->height;
  }

  bool View::configureOutstanding() const {
    if (m_toplevel == nullptr) {
      return false;
    }
    const wlr_xdg_surface* surface = m_toplevel->base;
    return surface->configure_idle != nullptr || surface->current.configure_serial != surface->scheduled_serial;
  }

  bool View::configureAcknowledged() const {
    if (m_toplevel == nullptr) {
      return true;
    }
    const wlr_xdg_surface* surface = m_toplevel->base;
    return surface->configure_idle == nullptr && surface->pending.configure_serial == surface->scheduled_serial;
  }

  bool View::configureSettled(uint32_t serial) const {
    return m_toplevel == nullptr || serialSettled(m_toplevel->base->current.configure_serial, serial);
  }

  bool View::retireFloatingSizeRequest() {
    if (!m_floatingSizeConfigure) {
      return true;
    }
    const FloatingSizeConfigure& sent = *m_floatingSizeConfigure;
    const wlr_box content = committedContentBox();
    const uint32_t serial = m_toplevel != nullptr ? m_toplevel->base->current.configure_serial : 0;
    if (!sent.settled(serial, m_floating.pendingSize(), {content.width, content.height}, sizeGrabTracksPointer())) {
      return false;
    }
    const bool settled = m_floating.retireSizeRequestIfSettled(sent.serial);
    if (settled) {
      m_floatingSizeConfigure.reset();
      m_pointerResizeSettling = false;
      resetPresentedSurface();
    }
    return settled;
  }

  bool View::roleInitialized() const { return m_toplevel == nullptr || m_toplevel->base->initialized; }

  bool View::openingConfigurePending() const { return m_toplevel != nullptr && m_toplevel->base->initial_commit; }

  void View::reassertRoleState() {
    if (m_toplevel != nullptr) {
      wlr_xdg_surface_schedule_configure(m_toplevel->base);
      return;
    }
    wlr_xwayland_surface_set_fullscreen(m_xsurface, m_xState.fullscreen || m_windowedFullscreen);
    wlr_xwayland_surface_set_maximized(m_xsurface, m_xState.maximized, m_xState.maximized);
  }

  void View::setTiledState(uint32_t edges) {
    if (m_toplevel != nullptr) {
      wlr_xdg_toplevel_set_tiled(m_toplevel, edges);
    }
  }

  bool View::shellParentRequested() const {
    return m_toplevel != nullptr ? m_toplevel->parent != nullptr : m_xsurface->parent != nullptr;
  }

  bool View::looksTiled() const {
    if (openingParented()) {
      return false;
    }
    if (m_xsurface != nullptr) {
      if (m_xsurface->modal) {
        return false;
      }
      for (const wlr_xwayland_net_wm_window_type type :
           {WLR_XWAYLAND_NET_WM_WINDOW_TYPE_DIALOG, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_SPLASH,
            WLR_XWAYLAND_NET_WM_WINDOW_TYPE_TOOLBAR, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_UTILITY}) {
        if (wlr_xwayland_surface_has_window_type(m_xsurface, type)) {
          return false;
        }
      }
    }
    // A fullscreen window fills the output whatever its size hints say. Wine pins a game window that does not match
    // the X monitor to a fixed size, which must not make it a floating dialog.
    if (requestedFullscreen()) {
      return true;
    }
    if (m_toplevel != nullptr) {
      const auto& state = m_toplevel->current;
      const bool fixedWidth = state.max_width > 0 && state.min_width == state.max_width;
      const bool fixedHeight = state.max_height > 0 && state.min_height == state.max_height;
      return !fixedWidth && !fixedHeight;
    }
    const xcb_size_hints_t* hints = m_xsurface->size_hints;
    if (hints == nullptr
        || (hints->flags & XCB_ICCCM_SIZE_HINT_P_MIN_SIZE) == 0
        || (hints->flags & XCB_ICCCM_SIZE_HINT_P_MAX_SIZE) == 0) {
      return true;
    }
    const bool fixedWidth = hints->max_width > 0 && hints->min_width == hints->max_width;
    const bool fixedHeight = hints->max_height > 0 && hints->min_height == hints->max_height;
    return !fixedWidth && !fixedHeight;
  }

  void View::sendXwaylandConfigure(int width, int height) {
    m_xScheduled = {.width = width, .height = height};
    syncXwaylandConfigure();
  }

  void View::syncXwaylandConfigure() {
    if (m_xsurface == nullptr || m_xsurface->surface == nullptr || m_contentTree == nullptr) {
      return;
    }
    if (m_deferXwaylandConfigure
        || (m_floatingSizeConfigure && m_floatingSizeConfigure->throttled && !m_xwaylandResizeConfigurePending)) {
      return;
    }
    m_xwaylandResizeConfigurePending = false;
    const XwaylandRegion region = xwaylandRegion();
    applyXwaylandScale(region.scale);
    const XwaylandFrameExtents extents = xwaylandFrameExtents(scheduledFullscreen() || m_windowedFullscreen);
    // The frame's position is its place in layout coordinates: a workspace slide moves the workspace tree around it
    // and does not change it. Its own animated motion is not published frame by frame either, because X clients, games
    // in particular, react to every move; the last tick of the animation publishes where the window came to rest.
    int baseX = region.toX(layoutX());
    int baseY = region.toY(layoutY());
    if (attachedUtility()) {
      // Publish the tool at the parent's last X position. Only the scene follows intermediate animation frames.
      const auto& parent = m_attachedTo->m_xConfigured;
      if (parent.x != INT_MIN) {
        const View& owner = *m_attachedTo;
        const XwaylandBox content = contentBoxFromSurface(
            owner.m_xsurface->width, owner.m_xsurface->height,
            owner.xwaylandFrameExtents(owner.scheduledFullscreen() || owner.m_windowedFullscreen)
        );
        baseX = parent.x + content.x + region.toXWidth(m_sceneTree->node.x);
        baseY = parent.y + content.y + region.toXHeight(m_sceneTree->node.y);
      }
    }
    const XwaylandBox inflated = inflateConfigureForExtents(
        baseX, baseY, m_xScheduled.width > 0 ? region.toXWidth(m_xScheduled.width) : 0,
        m_xScheduled.height > 0 ? region.toXHeight(m_xScheduled.height) : 0, extents
    );
    // X11 geometry is 16-bit: coordinates are signed, sizes unsigned and nonzero.
    constexpr int kMinCoordinate = std::numeric_limits<int16_t>::min();
    constexpr int kMaxCoordinate = std::numeric_limits<int16_t>::max();
    constexpr int kMaxSize = std::numeric_limits<uint16_t>::max();
    int lx = std::clamp(inflated.x, kMinCoordinate, kMaxCoordinate);
    int ly = std::clamp(inflated.y, kMinCoordinate, kMaxCoordinate);
    const bool moving = m_posX.animating() || m_posY.animating() || m_layoutMotion || openingInsetActive();
    if (scheduledFullscreen()) {
      // A fullscreen window is configured where its motion comes to rest, which is its column in a scrolling strip.
      // Publishing the pre-fullscreen position with the fullscreen size while the motion animates tells Wine its window
      // no longer covers the monitor, and Wine leaves fullscreen.
      lx = std::clamp(region.toX(layoutTargetX()), kMinCoordinate, kMaxCoordinate);
      ly = std::clamp(region.toY(layoutTargetY()), kMinCoordinate, kMaxCoordinate);
    } else if (moving && m_xConfigured.x != INT_MIN) {
      lx = m_xConfigured.x;
      ly = m_xConfigured.y;
    }
    // An axis the compositor leaves to the client keeps the size the X window has. A fullscreen window that switched
    // to an emulated mode keeps that mode's size.
    ClientSize size{.width = m_xsurface->width, .height = m_xsurface->height};
    if (attachedUtility() && m_xsurface->size_hints != nullptr) {
      // The tool's fixed dimensions are in X pixels, even when its parent changes output scale.
      size = {.width = m_xsurface->size_hints->min_width, .height = m_xsurface->size_hints->min_height};
    } else if (scheduledFullscreen() && m_xFullscreenSize) {
      size = *m_xFullscreenSize;
    } else {
      // The client's own pixels stand while they mean the scheduled layout size: a fractional scale does not always
      // convert back to them, and a client that insists on its size would ask forever. A whole output stays exact.
      // Covered by protocol/xwayland_scaled_size.
      const XwaylandBox requested = contentBoxFromSurface(m_xRequested.width, m_xRequested.height, extents);
      if (m_xScheduled.width > 0) {
        const bool own =
            m_xScheduled.width != region.layout.width && xToLayoutLength(requested.width) == m_xScheduled.width;
        size.width = own ? m_xRequested.width : inflated.width;
      }
      if (m_xScheduled.height > 0) {
        const bool own =
            m_xScheduled.height != region.layout.height && xToLayoutLength(requested.height) == m_xScheduled.height;
        size.height = own ? m_xRequested.height : inflated.height;
      }
    }
    const int width = std::clamp(size.width, 1, kMaxSize);
    const int height = std::clamp(size.height, 1, kMaxSize);
    if (lx == m_xConfigured.x
        && ly == m_xConfigured.y
        && width == m_xConfigured.width
        && height == m_xConfigured.height) {
      return;
    }
    m_xConfigured = {.x = lx, .y = ly, .width = width, .height = height};
    wlr_xwayland_surface_configure(
        m_xsurface, static_cast<int16_t>(lx), static_cast<int16_t>(ly), static_cast<uint16_t>(width),
        static_cast<uint16_t>(height)
    );
    // A tool has no motion of its own to trigger a final configure when its parent settles.
    for (View* tool : m_attachments) {
      tool->syncXwaylandConfigure();
    }
  }

  XwaylandRegion View::xwaylandRegion() const {
    const Output* output = currentOutput();
    return m_server->xwayland()->outputs().region(output != nullptr ? output->wlr() : nullptr, layoutX(), layoutY());
  }

  XwaylandFrameExtents View::xwaylandFrameExtents(bool fullscreen) const {
    if (fullscreen) {
      return {};
    }
    const wlr_surface* surface = m_xsurface->surface;
    const bool committed = surface != nullptr && surface->current.width > 0 && surface->current.height > 0;
    const int width = committed ? surface->current.width : m_xsurface->width;
    const int height = committed ? surface->current.height : m_xsurface->height;
    return frameExtentsForSurface(width, height, m_server->xwayland()->frameExtents(m_xsurface));
  }

  void View::placeAtXwaylandPosition() {
    const XwaylandRegion region = m_server->xwayland()->outputs().regionAtX(m_xsurface->x, m_xsurface->y);
    const XwaylandBox content = contentBoxFromSurface(
        m_xsurface->width, m_xsurface->height, xwaylandFrameExtents(scheduledFullscreen() || m_windowedFullscreen)
    );
    setPosition(region.toLayoutX(m_xsurface->x + content.x), region.toLayoutY(m_xsurface->y + content.y));
  }

  void View::applyXwaylandScale(double scale) {
    if (scale == m_xScale) {
      return;
    }
    m_xScale = scale;
    wlr_scene_subsurface_tree_set_scale(&m_contentTree->node, scale);
    if (m_captureScene != nullptr) {
      wlr_scene_subsurface_tree_set_scale(&m_captureScene->tree.node, scale);
    }
    syncXwaylandShape();
  }

  void View::syncXwaylandShape() {
    if (m_xsurface == nullptr || m_xsurface->surface == nullptr) {
      return;
    }
    wlr_surface* surface = m_xsurface->surface;
    const pixman_region32_t* shape = m_server->xwayland()->surfaceShape(surface);
    applySurfaceTreeShape(&m_contentTree->node, surface, shape);
    if (m_captureScene != nullptr) {
      applySurfaceTreeShape(&m_captureScene->tree.node, surface, shape);
    }
  }

  void View::onXwaylandShapeChanged(wl_listener* listener, void* data) {
    View* self = wl_container_of(listener, self, m_xShapeChanged); // NOLINT(modernize-use-auto)
    if (data != self->rootSurface()) {
      return;
    }
    self->syncXwaylandShape();
    self->m_presentation.setFullscreenOpaque(self->fullscreenOpaque());
    self->updateBlur();
    if (Overview* overview = self->m_server->overview()) {
      overview->onViewPresentationChanged(self);
    }
  }

  void View::onXwaylandFrameExtentsChanged(wl_listener* listener, void* data) {
    View* self = wl_container_of(listener, self, m_xFrameExtentsChanged); // NOLINT(modernize-use-auto)
    if (data != self->rootSurface()) {
      return;
    }
    self->handleXwaylandFrameExtentsChanged();
  }

  void View::handleXwaylandFrameExtentsChanged() {
    if (!m_mapped) {
      return;
    }
    resyncXwaylandGeometry();
    syncCaptureClip();
    applyPresentedSize();
    updateBlur();
    if (Overview* overview = m_server->overview()) {
      overview->onViewPresentationChanged(this);
    }
  }

  void View::syncXwaylandOpacity() {
    if (m_xsurface == nullptr) {
      return;
    }
    applyEffectiveOpacity();
    if (m_captureScene != nullptr) {
      (void)wlr_scene_node_set_surface_opacity(&m_captureScene->tree.node, xwaylandOpacity());
    }
  }

  void View::onXwaylandSetOpacity(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_xSetOpacity); // NOLINT(modernize-use-auto)
    self->syncXwaylandOpacity();
    self->m_presentation.setFullscreenOpaque(self->fullscreenOpaque());
    if (self->m_mapped) {
      self->updateBlur();
      if (Overview* overview = self->m_server->overview(); overview != nullptr && overview->active()) {
        overview->onViewPresentationChanged(self);
        self->scheduleFrame();
      }
    }
  }

  void View::onXwaylandSetIcon(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_xSetIcon); // NOLINT(modernize-use-auto)
    self->syncXwaylandIcon();
  }

  int View::xToLayoutLength(int length) const {
    return m_xScale == 1.0 ? length : static_cast<int>(std::lround(length / m_xScale));
  }

  void View::resyncXwaylandGeometry() {
    if (!m_mapped || m_xsurface == nullptr) {
      return;
    }
    m_xConfigured.x = INT_MIN;
    syncXwaylandConfigure();
  }

  void View::onXwaylandRequestConfigure(wl_listener* listener, void* data) {
    View* self = wl_container_of(listener, self, m_xRequestConfigure);
    self->handleXwaylandRequestConfigure(static_cast<const wlr_xwayland_surface_configure_event*>(data));
  }

  void View::onXwaylandRequestActivate(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_xRequestActivate);
    self->handleXwaylandRequestActivate();
  }

  void View::onXwaylandSetHints(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_xSetHints);
    self->handleXwaylandSetHints();
  }

  void View::onXwaylandRequestDemandsAttention(wl_listener* listener, void* /*data*/) {
    View* self = wl_container_of(listener, self, m_xRequestDemandsAttention);
    self->handleXwaylandRequestDemandsAttention();
  }

  void View::handleXwaylandRequestConfigure(const wlr_xwayland_surface_configure_event* event) {
    if ((event->mask & XCB_CONFIG_WINDOW_WIDTH) != 0) {
      m_xRequested.width = event->width;
    }
    if ((event->mask & XCB_CONFIG_WINDOW_HEIGHT) != 0) {
      m_xRequested.height = event->height;
    }
    if (!m_mapped) {
      // Before map the client owns its geometry; the opening configure at map replaces it.
      grantConfigureRequest(m_xsurface, event);
      return;
    }
    if ((event->mask & (XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y)) != 0) {
      updateUtilityOffset(event);
    }
    if (attachedUtility()) {
      // The parent lays out the tool and answers the request, including one clamped to the same position.
      m_xConfigured.x = INT_MIN;
      m_attachedTo->layoutAttachments();
      return;
    }
    // A request may name one axis only; the other keeps the configured size.
    const bool widthRequested = (event->mask & XCB_CONFIG_WINDOW_WIDTH) != 0;
    const bool heightRequested = (event->mask & XCB_CONFIG_WINDOW_HEIGHT) != 0;
    const int width = widthRequested ? event->width : m_xConfigured.width;
    const int height = heightRequested ? event->height : m_xConfigured.height;
    if (scheduledFullscreen() && (widthRequested || heightRequested)) {
      // A game that switches to an emulated RandR mode resizes its fullscreen window to that mode at the output origin.
      // Xwayland scales such a window up to the output through a viewport, but only while it is exactly that size.
      const XwaylandRegion region = xwaylandRegion();
      const int fullWidth = region.toXWidth(m_xScheduled.width);
      const int fullHeight = region.toXHeight(m_xScheduled.height);
      const int x = (event->mask & XCB_CONFIG_WINDOW_X) != 0 ? event->x : m_xConfigured.x;
      const int y = (event->mask & XCB_CONFIG_WINDOW_Y) != 0 ? event->y : m_xConfigured.y;
      const bool emulated = x == m_xConfigured.x
          && y == m_xConfigured.y
          && width > 0
          && height > 0
          && width <= fullWidth
          && height <= fullHeight
          && (width != fullWidth || height != fullHeight);
      m_xFullscreenSize = emulated ? std::optional<ClientSize>({.width = width, .height = height}) : std::nullopt;
    }
    if (!m_tiled
        && !scheduledFullscreen()
        && !scheduledMaximized()
        && !m_maximizedToEdges
        && !sizeGrabActive()
        && (widthRequested || heightRequested)
        && width > 0
        && height > 0
        && (width != m_xConfigured.width || height != m_xConfigured.height)) {
      // A floating window's size is the client's to choose; its position stays compositor-owned.
      const XwaylandBox content = contentBoxFromSurface(width, height, xwaylandFrameExtents(m_windowedFullscreen));
      requestFloatingSize(xToLayoutLength(content.width), xToLayoutLength(content.height));
    }
    // ICCCM expects a ConfigureNotify in reply even when the request is denied.
    if (m_floatingSizeConfigure && m_floatingSizeConfigure->throttled) {
      wlr_xwayland_surface_configure(m_xsurface, m_xsurface->x, m_xsurface->y, m_xsurface->width, m_xsurface->height);
      return;
    }
    m_xConfigured.x = INT_MIN;
    syncXwaylandConfigure();
  }

  void View::handleXwaylandRequestActivate() {
    // Client-initiated activation follows the untrusted xdg-activation policy.
    if (m_activated) {
      acknowledgeAttention();
      return;
    }
    if (!m_mapped) {
      deferActivation(false);
      return;
    }
    if (resolvedRules().focusOnActivate.value_or(config().general.focusOnActivate)) {
      m_server->focus().focusView(this, FocusReason::XdgActivation);
    } else {
      setUrgent(true);
    }
  }

  void View::handleXwaylandSetHints() {
    reconcileAttachment();
    m_server->focus().xwaylandHintsChanged(this);
    if (m_activated) {
      return;
    }
    // Removing WM_HINTS clears urgency as well, unless the window still demands attention through _NET_WM_STATE.
    setUrgent(xwaylandWantsAttention());
  }

  void View::handleXwaylandRequestDemandsAttention() {
    // _NET_WM_STATE_DEMANDS_ATTENTION is the EWMH way to ask for attention; Wine sends it for FlashWindowEx (the
    // flashing taskbar button on Windows). wlroots has already updated the flag; mirror it like the WM_HINTS urgency.
    if (m_activated) {
      // The window already has focus, so there is nothing to draw attention to: drop the request.
      acknowledgeAttention();
      return;
    }
    setUrgent(xwaylandWantsAttention());
  }

  bool View::xwaylandWantsAttention() const {
    if (m_xsurface == nullptr) {
      return false;
    }
    const bool hintUrgent = m_xsurface->hints != nullptr && xcb_icccm_wm_hints_get_urgency(m_xsurface->hints) != 0;
    return hintUrgent || m_xsurface->demands_attention;
  }

  void View::acknowledgeAttention() {
    // EWMH: the window manager removes DEMANDS_ATTENTION once the window has been activated.
    if (m_xsurface != nullptr && m_xsurface->demands_attention) {
      wlr_xwayland_surface_set_demands_attention(m_xsurface, false);
    }
    setUrgent(false);
  }

} // namespace umbriel
