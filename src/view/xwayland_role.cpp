#include "view/xwayland_role.h"

#include "config/config.h"
#include "core/listener.h"
#include "focus/focus_manager.h"
#include "overview/overview.h"
#include "scene/desktop_output.h"
#include "scene/surface_shape.h"
#include "view/size_hints.h"
#include "view/view.h"
#include "view/view_hooks.h"
#include "wlr.h"
#include "xwayland/window.h"
#include "xwayland/xwayland.h"

#include <algorithm>
#include <cstdint>

namespace umbriel {

  XwaylandRole::XwaylandRole(
      View& view, StateEvents& events, FocusManager& focus, Overview& overview, const ViewGrabHooks& grab,
      XwaylandWindow& window
  )
      : ShellRole(view, events), m_window(window), m_geometry(window.geometry()), m_xwayland(window.owner()),
        m_focus(focus), m_overview(overview), m_grab(grab), m_xsurface(window.xsurface()) {}

  void XwaylandRole::connect() {
    ShellRole::connect();
    m_window.manage({
        .classificationChanged = [this] { m_view.attachment().reconcile(); },
        .screenMoved = [this] { resync(); },
        .ended = [this] { associationEnded(); },
        .captureBlocked = [this] { return m_view.capture().blocked(); },
    });
    m_requestMove.notify = onRequestMove;
    wl_signal_add(&m_xsurface->events.request_move, &m_requestMove);
    m_requestResize.notify = onRequestResize;
    wl_signal_add(&m_xsurface->events.request_resize, &m_requestResize);
    m_requestMaximize.notify = onRequestMaximize;
    wl_signal_add(&m_xsurface->events.request_maximize, &m_requestMaximize);
    m_requestMinimize.notify = onRequestMinimize;
    wl_signal_add(&m_xsurface->events.request_minimize, &m_requestMinimize);
    m_requestFullscreen.notify = onRequestFullscreen;
    wl_signal_add(&m_xsurface->events.request_fullscreen, &m_requestFullscreen);
    m_setParent.notify = onSetParent;
    wl_signal_add(&m_xsurface->events.set_parent, &m_setParent);
    m_setTitle.notify = onSetTitle;
    wl_signal_add(&m_xsurface->events.set_title, &m_setTitle);
    m_setClass.notify = onSetClass;
    wl_signal_add(&m_xsurface->events.set_class, &m_setClass);
    m_requestConfigure.notify = onRequestConfigure;
    wl_signal_add(&m_xsurface->events.request_configure, &m_requestConfigure);
    m_requestActivate.notify = onRequestActivate;
    wl_signal_add(&m_xsurface->events.request_activate, &m_requestActivate);
    m_setHints.notify = onSetHints;
    wl_signal_add(&m_xsurface->events.set_hints, &m_setHints);
    m_requestDemandsAttention.notify = onRequestDemandsAttention;
    wl_signal_add(&m_xsurface->events.request_demands_attention, &m_requestDemandsAttention);
    m_setDecorations.notify = onSetDecorations;
    wl_signal_add(&m_xsurface->events.set_decorations, &m_setDecorations);
    m_shapeChanged.notify = onShapeChanged;
    wl_signal_add(m_xwayland.shapeChanged(), &m_shapeChanged);
    m_frameExtentsChanged.notify = onFrameExtentsChanged;
    wl_signal_add(m_xwayland.frameExtentsChanged(), &m_frameExtentsChanged);
    syncShape();
    m_setOpacity.notify = onSetOpacity;
    wl_signal_add(&m_xsurface->events.set_opacity, &m_setOpacity);
    syncOpacity();
    m_setIcon.notify = onSetIcon;
    wl_signal_add(&m_xsurface->events.set_icon, &m_setIcon);
    m_view.icon().syncXwayland();
  }

  void XwaylandRole::unlink() {
    // The role may have ended before the window goes, and its objects with it.
    if (m_requestMove.link.next == nullptr) {
      return;
    }
    ShellRole::unlink();
    for (wl_listener* listener :
         {&m_requestMove, &m_requestResize, &m_requestMaximize, &m_requestMinimize, &m_requestFullscreen,
          &m_requestConfigure, &m_requestActivate, &m_requestDemandsAttention, &m_setParent, &m_setTitle, &m_setClass,
          &m_setHints, &m_setDecorations, &m_setOpacity, &m_setIcon, &m_shapeChanged, &m_frameExtentsChanged}) {
      removeListener(*listener);
    }
    m_window.release();
    m_xsurface->data = nullptr;
  }

  wlr_scene_tree* XwaylandRole::createTree(wlr_scene_tree* parent) {
    wlr_scene_tree* tree = wlr_scene_tree_create(parent);
    wlr_scene_subsurface_tree_create(tree, surface());
    return tree;
  }

  void XwaylandRole::setTree(wlr_scene_tree* tree) {
    m_xsurface->data = tree;
    // Until the first configure places it, the window is drawn at the scale of the output its X position is on.
    applyScale(m_xwayland.outputs().regionAtX(m_xsurface->x, m_xsurface->y).scale);
  }

  void XwaylandRole::createMirror(wlr_scene_tree* parent) { wlr_scene_subsurface_tree_create(parent, surface()); }

  wlr_surface* XwaylandRole::surface() const { return m_xsurface->surface; }

  const pixman_region32_t* XwaylandRole::shape(wlr_surface* surface) const { return m_xwayland.surfaceShape(surface); }

  float XwaylandRole::opacity() const { return m_xsurface->opacity; }

  const char* XwaylandRole::title() const { return m_xsurface->title; }

  const char* XwaylandRole::appId() const { return m_xsurface->class_; }

  pid_t XwaylandRole::pid() const { return m_xsurface->pid > 0 ? m_xsurface->pid : -1; }

  wlr_surface* XwaylandRole::parentSurface() const {
    return m_xsurface->parent != nullptr ? m_xsurface->parent->surface : nullptr;
  }

  bool XwaylandRole::parentRequested() const { return m_xsurface->parent != nullptr; }

  void XwaylandRole::forEachSurface(SurfaceIterator iterator, void* data) const {
    if (m_xsurface->surface != nullptr) {
      wlr_surface_for_each_surface(m_xsurface->surface, iterator, data);
    }
  }

  bool XwaylandRole::requestedFullscreen() const { return m_xsurface->fullscreen; }

  bool XwaylandRole::requestedMaximized() const { return m_xsurface->maximized_vert && m_xsurface->maximized_horz; }

  SurfaceSize XwaylandRole::scheduledSize() const {
    const auto scheduled = m_geometry.scheduled();
    return {.width = scheduled.width, .height = scheduled.height};
  }

  SurfaceSize XwaylandRole::currentSize() const {
    const wlr_box box = geometry();
    return {.width = box.width, .height = box.height};
  }

  wlr_box XwaylandRole::geometry() const {
    const wlr_surface* surface = m_xsurface->surface;
    if (surface == nullptr) {
      return {};
    }
    const XwaylandBox content = contentBoxFromSurface(surface->current.width, surface->current.height, frameExtents());
    return {
        .x = toLayout(content.x),
        .y = toLayout(content.y),
        .width = toLayout(content.width),
        .height = toLayout(content.height),
    };
  }

  namespace {
    // WM_NORMAL_HINTS of an X11 window. Only the program-specified min and max sizes constrain the window.
    SizeHints x11SizeHints(const xcb_size_hints_t* sizeHints) {
      SizeHints hints;
      if (sizeHints == nullptr) {
        return hints;
      }
      if ((sizeHints->flags & XCB_ICCCM_SIZE_HINT_P_MIN_SIZE) != 0) {
        if (sizeHints->min_width > 0) {
          hints.minWidth = sizeHints->min_width;
        }
        if (sizeHints->min_height > 0) {
          hints.minHeight = sizeHints->min_height;
        }
      }
      if ((sizeHints->flags & XCB_ICCCM_SIZE_HINT_P_MAX_SIZE) != 0) {
        if (sizeHints->max_width > 0) {
          hints.maxWidth = sizeHints->max_width;
        }
        if (sizeHints->max_height > 0) {
          hints.maxHeight = sizeHints->max_height;
        }
      }
      return normalizedSizeHints(hints);
    }
  } // namespace

  SizeHints XwaylandRole::sizeHints() const {
    SizeHints hints = x11SizeHints(m_xsurface->size_hints);
    const XwaylandFrameExtents extents = frameExtents();
    const auto contentHint = [this](int hint, int margin) {
      return hint == 0 ? 0 : std::max(1, toLayout(hint - margin));
    };
    const int horizontal = extents.left + extents.right;
    const int vertical = extents.top + extents.bottom;
    hints.minWidth = contentHint(hints.minWidth, horizontal);
    hints.minHeight = contentHint(hints.minHeight, vertical);
    hints.maxWidth = contentHint(hints.maxWidth, horizontal);
    hints.maxHeight = contentHint(hints.maxHeight, vertical);
    return hints;
  }

  bool XwaylandRole::acceptsKeyboardFocus() const {
    // A plain NoInput top-level (xeyes, xclock) still takes focus so keybinds can manage it; a typed NoInput overlay,
    // such as Steam's on-screen keyboard, must not take the seat from the window it types into.
    const bool plainTopLevel = m_xsurface->parent == nullptr
        && (m_xsurface->window_type_len == 0
            || wlr_xwayland_surface_has_window_type(m_xsurface, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_NORMAL));
    return (wlr_xwayland_surface_icccm_input_model(m_xsurface) != WLR_ICCCM_INPUT_MODEL_NONE || plainTopLevel)
        && !passiveUtility();
  }

  bool XwaylandRole::looksTiled() const {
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
    // A fullscreen window fills the output whatever its size hints say. Wine pins a game window that does not match
    // the X monitor to a fixed size, which must not make it a floating dialog.
    if (requestedFullscreen()) {
      return true;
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

  void XwaylandRole::setWindowedFullscreen(bool windowed) {
    // Only the client's view of the state: scheduledFullscreen() stays the compositor's.
    m_windowedFullscreen = windowed;
    windowsChanged();
    wlr_xwayland_surface_set_fullscreen(m_xsurface, windowed);
    if (!m_xwayland.frameExtents(m_xsurface).empty()) {
      handleFrameExtentsChanged();
    }
  }

  void XwaylandRole::setFullscreen(bool fullscreen) {
    windowsChanged();
    m_windowedFullscreen = false;
    m_state.fullscreen = fullscreen;
    m_geometry.clearEmulatedMode();
    wlr_xwayland_surface_set_fullscreen(m_xsurface, fullscreen);
  }

  void XwaylandRole::setMaximized(bool maximized) {
    windowsChanged();
    m_state.maximized = maximized;
    wlr_xwayland_surface_set_maximized(m_xsurface, maximized, maximized);
  }

  void XwaylandRole::setActivated(bool activated) {
    m_state.activated = activated;
    if (activated) {
      // An ignored WM_CHANGE_STATE request can leave Wine waiting for a WM_STATE reply even though wlroots never
      // marked the surface minimized. Reassert NormalState on activation so the client can complete its restore.
      wlr_xwayland_surface_set_minimized(m_xsurface, false);
    }
    m_xwayland.activateSurface(m_xsurface, activated);
  }

  void XwaylandRole::reclaimFocus() { m_xwayland.activateSurface(m_xsurface, true); }

  void XwaylandRole::setMinimized(bool minimized) { wlr_xwayland_surface_set_minimized(m_xsurface, minimized); }

  void XwaylandRole::close() { wlr_xwayland_surface_close(m_xsurface); }

  std::expected<void, std::string> XwaylandRole::kill() {
    if (!m_xwayland.killClient(m_xsurface)) {
      return std::unexpected("failed to kill X11 client");
    }
    return {};
  }

  uint32_t XwaylandRole::configureSize(int width, int height) {
    m_geometry.schedule({.width = width, .height = height});
    syncConfigure();
    return 0;
  }

  void XwaylandRole::adoptScheduledSize(int width, int height) {
    m_geometry.adopt({.width = width, .height = height}, {.width = m_xsurface->width, .height = m_xsurface->height});
  }

  void XwaylandRole::reassert() {
    wlr_xwayland_surface_set_fullscreen(m_xsurface, m_state.fullscreen || m_windowedFullscreen);
    wlr_xwayland_surface_set_maximized(m_xsurface, m_state.maximized, m_state.maximized);
  }

  bool XwaylandRole::passiveUtility() const {
    return m_xsurface->parent != nullptr
        && wlr_xwayland_surface_has_window_type(m_xsurface, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_UTILITY)
        && m_xsurface->hints != nullptr
        && (m_xsurface->hints->flags & XCB_ICCCM_WM_HINT_INPUT) != 0
        && m_xsurface->hints->input == 0;
  }

  bool XwaylandRole::positionedUtility() const {
    if (m_xsurface->parent == nullptr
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
        && m_view.attachment().shellParent() == nullptr) {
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

  void XwaylandRole::updateUtilityOffset(const wlr_xwayland_surface_configure_event* request) {
    const auto* owner = m_xsurface->parent;
    if (owner == nullptr) {
      return;
    }
    // Both coordinates are in the X screen the client sees, even when the owner is mid-scroll or not yet mapped.
    const View* parent = m_view.attachment().shellParent();
    const XwaylandRole* parentRole = parent != nullptr ? parent->role().xwayland() : nullptr;
    const XwaylandRegion region =
        parentRole != nullptr ? parentRole->region() : m_xwayland.outputs().regionAtX(owner->x, owner->y);
    // A coordinate saturated at the X11 limit no longer gives us a reliable delta.
    if (request == nullptr
        || ((request->mask & XCB_CONFIG_WINDOW_X) != 0 && owner->x != INT16_MIN && owner->x != INT16_MAX)) {
      m_utilityOffset.x = region.toLayoutWidth((request != nullptr ? request->x : m_xsurface->x) - owner->x);
    }
    if (request == nullptr
        || ((request->mask & XCB_CONFIG_WINDOW_Y) != 0 && owner->y != INT16_MIN && owner->y != INT16_MAX)) {
      m_utilityOffset.y = region.toLayoutHeight((request != nullptr ? request->y : m_xsurface->y) - owner->y);
    }
  }

  void XwaylandRole::placeAtClientPosition() {
    const XwaylandRegion region = m_xwayland.outputs().regionAtX(m_xsurface->x, m_xsurface->y);
    const XwaylandFrameExtents extents = frameExtents();
    m_view.motion().setPosition(
        region.toLayoutX(m_xsurface->x + extents.left), region.toLayoutY(m_xsurface->y + extents.top)
    );
  }

  bool XwaylandRole::wantsAttention() const {
    const bool hintUrgent = m_xsurface->hints != nullptr && xcb_icccm_wm_hints_get_urgency(m_xsurface->hints) != 0;
    return hintUrgent || m_xsurface->demands_attention;
  }

  void XwaylandRole::withdrawAttention() {
    if (m_xsurface->demands_attention) {
      wlr_xwayland_surface_set_demands_attention(m_xsurface, false);
    }
  }

  XwaylandFrameExtents XwaylandRole::frameExtents() const {
    if (scheduledFullscreen() || m_windowedFullscreen) {
      return {};
    }
    const wlr_surface* surface = m_xsurface->surface;
    const bool committed = surface != nullptr && surface->current.width > 0 && surface->current.height > 0;
    const int width = committed ? surface->current.width : m_xsurface->width;
    const int height = committed ? surface->current.height : m_xsurface->height;
    return frameExtentsForSurface(width, height, m_xwayland.frameExtents(m_xsurface));
  }

  XwaylandRegion XwaylandRole::region() const {
    const DesktopOutput* output = m_view.currentOutput();
    return m_xwayland.outputs().region(
        output != nullptr ? output->wlr() : nullptr, m_view.motion().layoutX(), m_view.motion().layoutY()
    );
  }

  void XwaylandRole::applyScale(double scale) {
    if (scale == m_geometry.scale()) {
      return;
    }
    m_geometry.setScale(scale);
    wlr_scene_subsurface_tree_set_scale(&m_view.contentTree()->node, scale);
    if (wlr_scene_tree* tree = m_view.capture().tree()) {
      wlr_scene_subsurface_tree_set_scale(&tree->node, scale);
    }
    syncShape();
  }

  void XwaylandRole::syncShape() {
    if (m_xsurface->surface == nullptr) {
      return;
    }
    const pixman_region32_t* region = shape(m_xsurface->surface);
    applySurfaceTreeShape(&m_view.contentTree()->node, m_xsurface->surface, region);
    if (wlr_scene_tree* tree = m_view.capture().tree()) {
      applySurfaceTreeShape(&tree->node, m_xsurface->surface, region);
    }
  }

  void XwaylandRole::syncConfigure() {
    if (m_xsurface->surface == nullptr || !m_view.floatingSize().takeConfigureDue()) {
      return;
    }
    const XwaylandRegion region = this->region();
    applyScale(region.scale);
    ManagedXwaylandGeometry::Placement placement{
        .region = region,
        .extents = frameExtents(),
        // The frame's position is its place in layout coordinates: a workspace slide moves the workspace tree around
        // it and does not change it. Its own animated motion is not published frame by frame either, because X
        // clients, games in particular, react to every move; the last tick of the animation publishes where the window
        // came to rest.
        .x = region.toX(m_view.motion().layoutX()),
        .y = region.toY(m_view.motion().layoutY()),
        .fullscreen = scheduledFullscreen(),
        .moving = (m_view.motion().animating() || m_view.presentation().layoutMotion() || m_view.fade().insetActive()),
        .fixed = std::nullopt,
        .actual = {.width = m_xsurface->width, .height = m_xsurface->height},
    };
    if (placement.fullscreen) {
      // A fullscreen window is configured where its motion comes to rest, which is its column in a scrolling strip.
      // Publishing the pre-fullscreen position with the fullscreen size while the motion animates tells Wine its window
      // no longer covers the monitor, and Wine leaves fullscreen.
      placement.x = region.toX(m_view.motion().targetX());
      placement.y = region.toY(m_view.motion().targetY());
    } else if (m_view.attachment().utility()) {
      // Publish the tool at the parent's last X position. Only the scene follows intermediate animation frames.
      const XwaylandRole& owner = *m_view.attachment().parent()->role().xwayland();
      if (owner.m_geometry.placed()) {
        const XwaylandFrameExtents margins = owner.frameExtents();
        const wlr_scene_node& frame = m_view.sceneTree()->node;
        placement.x = owner.m_geometry.configured().x + margins.left + region.toXWidth(frame.x);
        placement.y = owner.m_geometry.configured().y + margins.top + region.toXHeight(frame.y);
      }
    }
    if (m_view.attachment().utility() && m_xsurface->size_hints != nullptr) {
      // The tool's fixed dimensions are in X pixels, even when its parent changes output scale.
      placement.fixed = {.width = m_xsurface->size_hints->min_width, .height = m_xsurface->size_hints->min_height};
    }
    const auto configure = m_geometry.next(placement);
    if (!configure) {
      return;
    }
    wlr_xwayland_surface_configure(
        m_xsurface, static_cast<int16_t>(configure->x), static_cast<int16_t>(configure->y),
        static_cast<uint16_t>(configure->width), static_cast<uint16_t>(configure->height)
    );
    // A tool has no motion of its own to trigger a final configure when its parent settles.
    for (View* tool : m_view.attachment().children()) {
      tool->role().placementChanged();
    }
  }

  void XwaylandRole::resync() {
    if (m_view.mapped()) {
      m_geometry.invalidate();
      syncConfigure();
    }
  }

  void XwaylandRole::associationEnded() {
    if (m_view.mapped()) {
      // Full unmap cleanup without a close snapshot: the window may live on in a replacement wrapper.
      m_view.handleUnmap(false);
    }
    m_view.roleDestroyed();
  }

  void XwaylandRole::handleRequestConfigure(const wlr_xwayland_surface_configure_event& event) {
    m_geometry.noteRequest(event);
    if (!m_view.mapped()) {
      // Before map the client owns its geometry; the opening configure at map replaces it.
      grantConfigureRequest(m_xsurface, &event);
      return;
    }
    if ((event.mask & (XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y)) != 0) {
      updateUtilityOffset(&event);
    }
    if (m_view.attachment().utility()) {
      // The parent lays out the tool and answers the request, including one clamped to the same position.
      m_geometry.invalidate();
      m_view.attachment().parent()->attachment().layoutChildren();
      return;
    }
    // A request may name one axis only; the other keeps the configured size.
    const bool widthRequested = (event.mask & XCB_CONFIG_WINDOW_WIDTH) != 0;
    const bool heightRequested = (event.mask & XCB_CONFIG_WINDOW_HEIGHT) != 0;
    const auto& configured = m_geometry.configured();
    const int width = widthRequested ? event.width : configured.width;
    const int height = heightRequested ? event.height : configured.height;
    if (scheduledFullscreen() && (widthRequested || heightRequested)) {
      m_geometry.noteFullscreenRequest(event, region());
    }
    if (!m_view.placement().tiled()
        && !scheduledFullscreen()
        && !scheduledMaximized()
        && !m_view.maximize().toEdges()
        && !m_view.presentation().sizeGrabActive()
        && (widthRequested || heightRequested)
        && width > 0
        && height > 0
        && (width != configured.width || height != configured.height)) {
      // A floating window's size is the client's to choose; its position stays compositor-owned.
      const XwaylandBox content = contentBoxFromSurface(width, height, frameExtents());
      m_view.floatingSize().request(toLayout(content.width), toLayout(content.height));
    }
    // ICCCM expects a ConfigureNotify in reply even when the request is denied.
    if (m_view.floatingSize().throttled()) {
      wlr_xwayland_surface_configure(m_xsurface, m_xsurface->x, m_xsurface->y, m_xsurface->width, m_xsurface->height);
      return;
    }
    m_geometry.invalidate();
    syncConfigure();
  }

  void XwaylandRole::handleRequestActivate() {
    // Client-initiated activation follows the untrusted xdg-activation policy.
    if (m_view.activation().activated()) {
      m_view.activation().acknowledgeAttention();
      return;
    }
    if (!m_view.mapped()) {
      m_view.opening().deferActivation(false);
      return;
    }
    if (m_view.rules().resolved().focusOnActivate.value_or(config().general.focusOnActivate)) {
      m_focus.focusView(&m_view, FocusReason::XdgActivation);
    } else {
      m_view.activation().setUrgent(true);
    }
  }

  void XwaylandRole::handleAttention() {
    if (m_view.activation().activated()) {
      return;
    }
    // Removing WM_HINTS clears urgency as well, unless the window still demands attention through _NET_WM_STATE.
    m_view.activation().setUrgent(wantsAttention());
  }

  void XwaylandRole::handleFrameExtentsChanged() {
    if (!m_view.mapped()) {
      return;
    }
    resync();
    m_view.presentation().syncCaptureClip();
    m_view.presentation().applySize();
    m_view.blur().update();
    m_overview.onViewPresentationChanged(&m_view);
  }

  void XwaylandRole::syncOpacity() {
    m_view.opacity().apply();
    if (wlr_scene_tree* tree = m_view.capture().tree()) {
      (void)wlr_scene_node_set_surface_opacity(&tree->node, opacity());
    }
  }

  void XwaylandRole::onRequestMove(wl_listener* listener, void* /*data*/) {
    XwaylandRole* self = wl_container_of(listener, self, m_requestMove); // NOLINT(modernize-use-auto)
    if (config().input.clientWindowDrag) {
      self->m_grab.moveRequested(self->m_view, nullptr, 0);
    }
  }

  void XwaylandRole::onRequestResize(wl_listener* listener, void* data) {
    XwaylandRole* self = wl_container_of(listener, self, m_requestResize); // NOLINT(modernize-use-auto)
    if (!self->m_view.attachment().utility()) {
      self->m_grab.resizeRequested(self->m_view, nullptr, 0, static_cast<wlr_xwayland_resize_event*>(data)->edges);
    }
  }

  void XwaylandRole::onRequestMaximize(wl_listener* listener, void* /*data*/) {
    XwaylandRole* self = wl_container_of(listener, self, m_requestMaximize); // NOLINT(modernize-use-auto)
    self->m_view.maximize().handleRequest();
  }

  void XwaylandRole::onRequestMinimize(wl_listener* listener, void* data) {
    XwaylandRole* self = wl_container_of(listener, self, m_requestMinimize); // NOLINT(modernize-use-auto)
    // WM_CHANGE_STATE can also ask for NormalState.
    self->m_view.minimize().handleRequest(static_cast<wlr_xwayland_minimize_event*>(data)->minimize);
  }

  void XwaylandRole::onRequestFullscreen(wl_listener* listener, void* /*data*/) {
    XwaylandRole* self = wl_container_of(listener, self, m_requestFullscreen); // NOLINT(modernize-use-auto)
    self->m_view.fullscreen().handleRequest();
  }

  void XwaylandRole::onRequestConfigure(wl_listener* listener, void* data) {
    XwaylandRole* self = wl_container_of(listener, self, m_requestConfigure); // NOLINT(modernize-use-auto)
    self->handleRequestConfigure(*static_cast<const wlr_xwayland_surface_configure_event*>(data));
  }

  void XwaylandRole::onRequestActivate(wl_listener* listener, void* /*data*/) {
    XwaylandRole* self = wl_container_of(listener, self, m_requestActivate); // NOLINT(modernize-use-auto)
    self->handleRequestActivate();
  }

  void XwaylandRole::onRequestDemandsAttention(wl_listener* listener, void* /*data*/) {
    XwaylandRole* self = wl_container_of(listener, self, m_requestDemandsAttention); // NOLINT(modernize-use-auto)
    // _NET_WM_STATE_DEMANDS_ATTENTION is the EWMH way to ask for attention; Wine sends it for FlashWindowEx (the
    // flashing taskbar button on Windows). wlroots has already updated the flag; mirror it like the WM_HINTS urgency.
    if (self->m_view.activation().activated()) {
      // The window already has focus, so there is nothing to draw attention to: drop the request.
      self->m_view.activation().acknowledgeAttention();
      return;
    }
    self->handleAttention();
  }

  void XwaylandRole::onSetParent(wl_listener* listener, void* /*data*/) {
    XwaylandRole* self = wl_container_of(listener, self, m_setParent); // NOLINT(modernize-use-auto)
    self->m_view.handleSetParent();
  }

  void XwaylandRole::onSetTitle(wl_listener* listener, void* /*data*/) {
    XwaylandRole* self = wl_container_of(listener, self, m_setTitle); // NOLINT(modernize-use-auto)
    self->m_view.handleSetTitle();
  }

  void XwaylandRole::onSetClass(wl_listener* listener, void* /*data*/) {
    XwaylandRole* self = wl_container_of(listener, self, m_setClass); // NOLINT(modernize-use-auto)
    self->m_view.handleSetAppId();
  }

  void XwaylandRole::onSetHints(wl_listener* listener, void* /*data*/) {
    XwaylandRole* self = wl_container_of(listener, self, m_setHints); // NOLINT(modernize-use-auto)
    self->m_view.attachment().reconcile();
    self->m_focus.xwaylandHintsChanged(&self->m_view);
    self->handleAttention();
  }

  void XwaylandRole::onSetDecorations(wl_listener* listener, void* /*data*/) {
    XwaylandRole* self = wl_container_of(listener, self, m_setDecorations); // NOLINT(modernize-use-auto)
    self->m_view.chrome().refreshTitleBar();
  }

  void XwaylandRole::onSetOpacity(wl_listener* listener, void* /*data*/) {
    XwaylandRole* self = wl_container_of(listener, self, m_setOpacity); // NOLINT(modernize-use-auto)
    View& view = self->m_view;
    self->syncOpacity();
    view.presentation().syncFullscreenOpaque();
    if (view.mapped()) {
      view.blur().update();
      if (self->m_overview.active()) {
        self->m_overview.onViewPresentationChanged(&view);
        view.scheduleFrame();
      }
    }
  }

  void XwaylandRole::onSetIcon(wl_listener* listener, void* /*data*/) {
    XwaylandRole* self = wl_container_of(listener, self, m_setIcon); // NOLINT(modernize-use-auto)
    self->m_view.icon().syncXwayland();
  }

  void XwaylandRole::onShapeChanged(wl_listener* listener, void* data) {
    XwaylandRole* self = wl_container_of(listener, self, m_shapeChanged); // NOLINT(modernize-use-auto)
    if (data != self->surface()) {
      return;
    }
    self->syncShape();
    self->m_view.presentation().syncFullscreenOpaque();
    self->m_view.blur().update();
    self->m_overview.onViewPresentationChanged(&self->m_view);
  }

  void XwaylandRole::onFrameExtentsChanged(wl_listener* listener, void* data) {
    XwaylandRole* self = wl_container_of(listener, self, m_frameExtentsChanged); // NOLINT(modernize-use-auto)
    if (data == self->surface()) {
      self->handleFrameExtentsChanged();
    }
  }

} // namespace umbriel
