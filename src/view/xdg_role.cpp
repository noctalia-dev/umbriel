#include "view/xdg_role.h"

#include "config/config.h"
#include "config/resolve_rules.h"
#include "core/client_pid.h"
#include "core/listener.h"
#include "view/client_frames.h"
#include "view/floating.h"
#include "view/popup.h"
#include "view/size_hints.h"
#include "view/view.h"
#include "view/view_hooks.h"
#include "wlr.h"

#include <cerrno>
#include <csignal>
#include <cstring>
#include <unistd.h>

namespace umbriel {

  namespace {
    // xdg_toplevel.wm_capabilities; the installed protocol headers only carry the enum, not the event version.
    constexpr int kWmCapabilitiesSinceVersion = 5;
  } // namespace

  XdgRole::XdgRole(
      View& view, StateEvents& events, ClientFrames& frames, const ViewGrabHooks& grab,
      const std::function<const wlr_security_context_v1_state*(const wl_client*)>& securityContext,
      wlr_xdg_toplevel* toplevel
  )
      : ShellRole(view, events), m_frames(frames), m_grab(grab), m_toplevel(toplevel) {
    // Copied at creation: the context is gone before a disconnecting client's windows unmap, while rules such as
    // block_capture must still cover the close animation. Pinned by rule/sandbox_engine.
    if (const wlr_security_context_v1_state* context = securityContext(wl_resource_get_client(toplevel->resource));
        context != nullptr) {
      m_sandboxEngine = ruleText(context->sandbox_engine);
    }
  }

  void XdgRole::connect() {
    ShellRole::connect();
    m_configure.notify = onConfigure;
    wl_signal_add(&m_toplevel->base->events.configure, &m_configure);
    m_destroy.notify = onDestroy;
    wl_signal_add(&m_toplevel->events.destroy, &m_destroy);
    m_requestMove.notify = onRequestMove;
    wl_signal_add(&m_toplevel->events.request_move, &m_requestMove);
    m_requestResize.notify = onRequestResize;
    wl_signal_add(&m_toplevel->events.request_resize, &m_requestResize);
    m_requestMaximize.notify = onRequestMaximize;
    wl_signal_add(&m_toplevel->events.request_maximize, &m_requestMaximize);
    m_requestMinimize.notify = onRequestMinimize;
    wl_signal_add(&m_toplevel->events.request_minimize, &m_requestMinimize);
    m_requestFullscreen.notify = onRequestFullscreen;
    wl_signal_add(&m_toplevel->events.request_fullscreen, &m_requestFullscreen);
    m_setParent.notify = onSetParent;
    wl_signal_add(&m_toplevel->events.set_parent, &m_setParent);
    m_setTitle.notify = onSetTitle;
    wl_signal_add(&m_toplevel->events.set_title, &m_setTitle);
    m_setAppId.notify = onSetAppId;
    wl_signal_add(&m_toplevel->events.set_app_id, &m_setAppId);
    // wlroots prepares the first capabilities event before exposing the toplevel. Adjust that pending event directly,
    // because the public setter schedules a configure and the surface is not initialized until its initial commit.
    m_toplevel->scheduled.wm_capabilities &= ~WLR_XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE;
  }

  void XdgRole::unlink() {
    // The role may have ended before the window goes, and its objects with it.
    if (m_requestMove.link.next == nullptr) {
      return;
    }
    ShellRole::unlink();
    for (wl_listener* listener :
         {&m_configure, &m_destroy, &m_requestMove, &m_requestResize, &m_requestMaximize, &m_requestMinimize,
          &m_requestFullscreen, &m_setParent, &m_setTitle, &m_setAppId}) {
      removeListener(*listener);
    }
    // Popups of a role that outlives its window must not keep blur nodes of the scene that goes with it.
    forEachPopupSurface(
        [](wlr_surface* surface, int, int, void*) {
          if (Popup* popup = Popup::fromSurface(surface)) {
            popup->forgetBlur();
          }
        },
        nullptr
    );
    m_toplevel->base->data = nullptr;
  }

  wlr_scene_tree* XdgRole::createTree(wlr_scene_tree* parent) {
    return wlr_scene_xdg_surface_create(parent, m_toplevel->base);
  }

  void XdgRole::setTree(wlr_scene_tree* tree) { m_toplevel->base->data = tree; }

  void XdgRole::createMirror(wlr_scene_tree* parent) { wlr_scene_xdg_surface_create(parent, m_toplevel->base); }

  wlr_surface* XdgRole::surface() const { return m_toplevel->base->surface; }

  const char* XdgRole::title() const { return m_toplevel->title; }

  const char* XdgRole::appId() const { return m_toplevel->app_id; }

  pid_t XdgRole::pid() const { return surfaceClientPid(surface()); }

  wlr_surface* XdgRole::parentSurface() const {
    return m_toplevel->parent != nullptr && m_toplevel->parent->base != nullptr ? m_toplevel->parent->base->surface
                                                                                : nullptr;
  }

  bool XdgRole::parentRequested() const { return m_toplevel->parent != nullptr; }

  void XdgRole::forEachSurface(SurfaceIterator iterator, void* data) const {
    wlr_xdg_surface_for_each_surface(m_toplevel->base, iterator, data);
  }

  void XdgRole::forEachPopupSurface(SurfaceIterator iterator, void* data) const {
    wlr_xdg_surface_for_each_popup_surface(m_toplevel->base, iterator, data);
  }

  bool XdgRole::scheduledFullscreen() const { return m_toplevel->scheduled.fullscreen && !m_windowedFullscreen; }

  bool XdgRole::leavingWindowedFullscreen() const {
    return m_windowedExitSerial && !configureSettled(*m_windowedExitSerial);
  }

  bool XdgRole::currentFullscreen() const {
    return m_toplevel->current.fullscreen && !m_windowedFullscreen && !leavingWindowedFullscreen();
  }

  bool XdgRole::scheduledMaximized() const { return m_toplevel->scheduled.maximized; }

  bool XdgRole::currentMaximized() const { return m_toplevel->current.maximized; }

  bool XdgRole::scheduledActivated() const { return m_toplevel->scheduled.activated; }

  bool XdgRole::requestedFullscreen() const { return m_toplevel->requested.fullscreen; }

  bool XdgRole::requestedMaximized() const { return m_toplevel->requested.maximized; }

  SurfaceSize XdgRole::scheduledSize() const {
    return {.width = m_toplevel->scheduled.width, .height = m_toplevel->scheduled.height};
  }

  SurfaceSize XdgRole::currentSize() const {
    return {.width = m_toplevel->current.width, .height = m_toplevel->current.height};
  }

  wlr_box XdgRole::geometry() const { return m_toplevel->base->geometry; }

  SizeHints XdgRole::sizeHints() const { return xdgSizeHints(m_toplevel); }

  bool XdgRole::looksTiled() const {
    if (requestedFullscreen()) {
      return true;
    }
    const auto& state = m_toplevel->current;
    const bool fixedWidth = state.max_width > 0 && state.min_width == state.max_width;
    const bool fixedHeight = state.max_height > 0 && state.min_height == state.max_height;
    return !fixedWidth && !fixedHeight;
  }

  void XdgRole::setWindowedFullscreen(bool windowed) {
    m_windowedFullscreen = windowed;
    windowsChanged();
    const uint32_t serial = wlr_xdg_toplevel_set_fullscreen(m_toplevel, windowed);
    m_windowedExitSerial = windowed ? std::nullopt : std::optional(serial);
  }

  void XdgRole::windowUnmapped() {
    ShellRole::windowUnmapped();
    m_windowedExitSerial.reset();
  }

  void XdgRole::setFullscreen(bool fullscreen) {
    windowsChanged();
    const bool windowedExit = !fullscreen && (m_windowedFullscreen || leavingWindowedFullscreen());
    m_windowedFullscreen = false;
    const uint32_t serial = wlr_xdg_toplevel_set_fullscreen(m_toplevel, fullscreen);
    m_windowedExitSerial = windowedExit ? std::optional(serial) : std::nullopt;
  }

  void XdgRole::setMaximized(bool maximized) {
    windowsChanged();
    wlr_xdg_toplevel_set_maximized(m_toplevel, maximized);
  }

  void XdgRole::setActivated(bool activated) { wlr_xdg_toplevel_set_activated(m_toplevel, activated); }

  void XdgRole::setTiled(uint32_t edges) { wlr_xdg_toplevel_set_tiled(m_toplevel, edges); }

  void XdgRole::offerMinimize(bool offered) {
    if (!initialized() || wl_resource_get_version(m_toplevel->resource) < kWmCapabilitiesSinceVersion) {
      return;
    }
    const uint32_t caps = m_toplevel->scheduled.wm_capabilities;
    const uint32_t wanted =
        offered ? caps | WLR_XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE : caps & ~WLR_XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE;
    if (wanted != caps) {
      wlr_xdg_toplevel_set_wm_capabilities(m_toplevel, wanted);
    }
  }

  void XdgRole::setSuspended(bool suspended) {
    // A client bound below version 6 never sees the state, so it keeps the background frame callbacks instead.
    if (!initialized()
        || wl_resource_get_version(m_toplevel->resource) < XDG_TOPLEVEL_STATE_SUSPENDED_SINCE_VERSION
        || m_toplevel->scheduled.suspended == suspended) {
      return;
    }
    wlr_xdg_toplevel_set_suspended(m_toplevel, suspended);
  }

  bool XdgRole::suspended() const { return m_toplevel->scheduled.suspended; }

  void XdgRole::close() { wlr_xdg_toplevel_send_close(m_toplevel); }

  std::expected<void, std::string> XdgRole::kill() {
    const pid_t clientPid = pid();
    // Nonpositive PIDs signal process groups rather than an individual client.
    if (clientPid <= 1 || clientPid == getpid()) {
      return std::unexpected("window has no killable client process");
    }
    if (::kill(clientPid, SIGKILL) != 0) {
      return std::unexpected(std::string("failed to kill window process: ") + std::strerror(errno));
    }
    return {};
  }

  bool XdgRole::initialized() const { return m_toplevel->base->initialized; }

  bool XdgRole::openingConfigurePending() const { return m_toplevel->base->initial_commit; }

  uint32_t XdgRole::configureSize(int width, int height) {
    return wlr_xdg_toplevel_set_size(m_toplevel, width, height);
  }

  void XdgRole::adoptScheduledSize(int width, int height) {
    m_toplevel->scheduled.width = width;
    m_toplevel->scheduled.height = height;
  }

  void XdgRole::reassert() { wlr_xdg_surface_schedule_configure(m_toplevel->base); }

  bool XdgRole::configureOutstanding() const {
    const wlr_xdg_surface* surface = m_toplevel->base;
    return surface->configure_idle != nullptr || surface->current.configure_serial != surface->scheduled_serial;
  }

  std::optional<uint32_t> XdgRole::outstandingSerial() const {
    const wlr_xdg_surface* surface = m_toplevel->base;
    return surface->configure_idle != nullptr || !wl_list_empty(&surface->configure_list)
        ? std::optional(surface->scheduled_serial)
        : std::nullopt;
  }

  bool XdgRole::configureAcknowledged() const {
    const wlr_xdg_surface* surface = m_toplevel->base;
    return surface->configure_idle == nullptr && surface->pending.configure_serial == surface->scheduled_serial;
  }

  bool XdgRole::configureSettled(uint32_t serial) const { return serialSettled(committedSerial(), serial); }

  uint32_t XdgRole::committedSerial() const { return m_toplevel->base->current.configure_serial; }

  void XdgRole::onConfigure(wl_listener* listener, void* /*data*/) {
    XdgRole* self = wl_container_of(listener, self, m_configure); // NOLINT(modernize-use-auto)
    // A client that draws only on frame callbacks needs one to commit the new state, even while nothing draws it.
    self->m_frames.arm();
  }

  void XdgRole::onDestroy(wl_listener* listener, void* /*data*/) {
    XdgRole* self = wl_container_of(listener, self, m_destroy); // NOLINT(modernize-use-auto)
    self->m_view.roleDestroyed();
  }

  void XdgRole::onRequestMove(wl_listener* listener, void* data) {
    XdgRole* self = wl_container_of(listener, self, m_requestMove); // NOLINT(modernize-use-auto)
    const auto& event = *static_cast<wlr_xdg_toplevel_move_event*>(data);
    if (config().input.clientWindowDrag) {
      self->m_grab.moveRequested(self->m_view, event.seat, event.serial);
    }
  }

  void XdgRole::onRequestResize(wl_listener* listener, void* data) {
    XdgRole* self = wl_container_of(listener, self, m_requestResize); // NOLINT(modernize-use-auto)
    const auto& event = *static_cast<wlr_xdg_toplevel_resize_event*>(data);
    self->m_grab.resizeRequested(self->m_view, event.seat, event.serial, event.edges);
  }

  void XdgRole::onRequestMaximize(wl_listener* listener, void* /*data*/) {
    XdgRole* self = wl_container_of(listener, self, m_requestMaximize); // NOLINT(modernize-use-auto)
    self->m_view.maximize().handleRequest();
  }

  void XdgRole::onRequestMinimize(wl_listener* listener, void* /*data*/) {
    XdgRole* self = wl_container_of(listener, self, m_requestMinimize); // NOLINT(modernize-use-auto)
    self->m_view.minimize().handleRequest(true);
  }

  void XdgRole::onRequestFullscreen(wl_listener* listener, void* /*data*/) {
    XdgRole* self = wl_container_of(listener, self, m_requestFullscreen); // NOLINT(modernize-use-auto)
    self->m_view.fullscreen().handleRequest();
  }

  void XdgRole::onSetParent(wl_listener* listener, void* /*data*/) {
    XdgRole* self = wl_container_of(listener, self, m_setParent); // NOLINT(modernize-use-auto)
    self->m_view.handleSetParent();
  }

  void XdgRole::onSetTitle(wl_listener* listener, void* /*data*/) {
    XdgRole* self = wl_container_of(listener, self, m_setTitle); // NOLINT(modernize-use-auto)
    self->m_view.handleSetTitle();
  }

  void XdgRole::onSetAppId(wl_listener* listener, void* /*data*/) {
    XdgRole* self = wl_container_of(listener, self, m_setAppId); // NOLINT(modernize-use-auto)
    self->m_view.handleSetAppId();
  }

} // namespace umbriel
