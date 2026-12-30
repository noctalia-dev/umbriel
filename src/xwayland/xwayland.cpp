#include "xwayland/xwayland.h"

#include "config/config.h"
#include "core/log.h"
#include "core/seat_focus.h"
#include "core/session_state.h"
#include "layer/layer_surfaces.h"
#include "scene/desktop_outputs.h"
#include "scene/scene_roots.h"
#include "wlr.h"
#include "xwayland/frame_extents.h"
#include "xwayland/primary.h"
#include "xwayland/shape.h"
#include "xwayland/unmanaged.h"
#include "xwayland/window.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <format>
#include <span>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace umbriel {

  namespace {
    constexpr Logger kLog("xwayland");

    // Interns `names` over a short-lived connection, so no reply is awaited on the window manager's connection.
    // Unresolved names stay XCB_ATOM_NONE.
    template <size_t N>
    std::array<xcb_atom_t, N> resolveAtoms(const char* displayName, const std::array<const char*, N>& names) {
      std::array<xcb_atom_t, N> atoms{};
      atoms.fill(XCB_ATOM_NONE);
      if (displayName == nullptr) {
        return atoms;
      }
      xcb_connection_t* connection = xcb_connect(displayName, nullptr);
      if (connection == nullptr || xcb_connection_has_error(connection) != 0) {
        if (connection != nullptr) {
          xcb_disconnect(connection);
        }
        return atoms;
      }
      std::array<xcb_intern_atom_cookie_t, N> cookies{};
      for (size_t i = 0; i < N; ++i) {
        cookies[i] = xcb_intern_atom(connection, 0, static_cast<uint16_t>(std::strlen(names[i])), names[i]);
      }
      for (size_t i = 0; i < N; ++i) {
        xcb_intern_atom_reply_t* reply = xcb_intern_atom_reply(connection, cookies[i], nullptr);
        if (reply != nullptr) {
          atoms[i] = reply->atom;
        }
        std::free(reply);
      }
      xcb_disconnect(connection);
      return atoms;
    }
  } // namespace

  void grantConfigureRequest(wlr_xwayland_surface* xsurface, const wlr_xwayland_surface_configure_event* event) {
    const uint16_t mask = event->mask;
    wlr_xwayland_surface_configure(
        xsurface, (mask & XCB_CONFIG_WINDOW_X) != 0 ? event->x : xsurface->x,
        (mask & XCB_CONFIG_WINDOW_Y) != 0 ? event->y : xsurface->y,
        (mask & XCB_CONFIG_WINDOW_WIDTH) != 0 ? event->width : xsurface->width,
        (mask & XCB_CONFIG_WINDOW_HEIGHT) != 0 ? event->height : xsurface->height
    );
  }

  Xwayland::Xwayland(
      wl_display* display, wlr_compositor* compositor, SceneContext scene, SessionContext session,
      const LayerSurfaces& layers, Hooks hooks
  )
      : m_scene(scene), m_session(session), m_layers(layers), m_hooks(std::move(hooks)),
        m_nativeResolution(config().general.xwaylandNativeResolution),
        m_xsettingsEnabled(config().general.xwaylandXsettings) {
    m_wlr = wlr_xwayland_create(display, compositor, /*lazy=*/true);
    if (m_wlr == nullptr) {
      kLog.error("failed to create the Xwayland server");
      return;
    }
    m_outputs = std::make_unique<XwaylandOutputs>(display, m_scene.outputs.layout(), m_nativeResolution);
    m_frameExtents = std::make_unique<XwaylandFrameExtentsTracker>();
    m_shapes = std::make_unique<XwaylandShapes>(display);
    m_primary = std::make_unique<XwaylandPrimary>(display);
    m_wlr->data = this;
    m_wlr->user_event_handler = onXEvent;
    // wlroots drops the seat whenever the window manager goes away, which happens each time the lazy Xwayland exits
    // with its last client, so hand it over again before every start. wlroots passes the seat to the window manager
    // when Xwayland is ready; setting it from the ready handler instead makes X requests there that can leave the
    // first client's MapRequest unread in xcb's queue.
    m_serverStart.notify = onServerStart;
    m_clientDestroy.notify = onClientDestroy;
    wl_signal_add(&m_wlr->server->events.start, &m_serverStart);
    m_ready.notify = onReady;
    wl_signal_add(&m_wlr->events.ready, &m_ready);
    m_newSurface.notify = onNewSurface;
    wl_signal_add(&m_wlr->events.new_surface, &m_newSurface);
    m_focusClearTimer = wl_event_loop_add_timer(wl_display_get_event_loop(display), onFocusClearTimer, this);
    m_selectionRefreshTimer =
        wl_event_loop_add_timer(wl_display_get_event_loop(display), onSelectionRefreshTimer, this);
    m_keyboardFocusChange.notify = onKeyboardFocusChange;
    wl_signal_add(&m_session.seat.seat()->keyboard_state.events.focus_change, &m_keyboardFocusChange);
    kLog.info("Xwayland listening on DISPLAY={}", m_wlr->display_name);
  }

  Xwayland::~Xwayland() {
    if (m_ownsEiSocketEnvironment) {
      if (m_inheritedEiSocket) {
        setenv("LIBEI_SOCKET", m_inheritedEiSocket->c_str(), 1);
      } else {
        unsetenv("LIBEI_SOCKET");
      }
    }
    if (m_wlr == nullptr) {
      return;
    }
    wl_list_remove(&m_keyboardFocusChange.link);
    if (m_selectionRefreshTimer != nullptr) {
      wl_event_source_remove(m_selectionRefreshTimer);
    }
    // Windows only detach here; the server deletes views before destroying this.
    m_windows.clear();
    m_wlr->user_event_handler = nullptr;
    m_wlr->data = nullptr;
    m_frameExtents.reset();
    m_shapes.reset();
    m_primary.reset();
    if (m_clientDestroy.link.next != nullptr) {
      wl_list_remove(&m_clientDestroy.link);
    }
    wl_list_remove(&m_serverStart.link);
    wl_list_remove(&m_ready.link);
    wl_list_remove(&m_newSurface.link);
    if (m_focusClearTimer != nullptr) {
      wl_event_source_remove(m_focusClearTimer);
    }
    wlr_xwayland_destroy(m_wlr);
  }

  const char* Xwayland::displayName() const { return m_wlr != nullptr ? m_wlr->display_name : nullptr; }

  bool Xwayland::setInputSocket(int fd) {
    if (m_ownsEiSocketEnvironment) {
      return true;
    }
    if (const char* inherited = std::getenv("LIBEI_SOCKET")) {
      m_inheritedEiSocket = inherited;
    }
    // Xwayland inherits this endpoint. The unlinked socket stays pinned by a CLOEXEC descriptor in the compositor;
    // unrelated applications do not inherit that descriptor or receive authority to connect.
    const auto path = fd >= 0 ? std::format("/proc/{}/fd/{}", getpid(), fd) : std::string("/proc/self/fd/-1");
    m_ownsEiSocketEnvironment = setenv("LIBEI_SOCKET", path.c_str(), 1) == 0;
    return m_ownsEiSocketEnvironment;
  }

  bool Xwayland::authenticateInputPeer(pid_t peer) const {
    if (peer <= 0 || peer == getpid() || m_inputSocketInode == 0) {
      return false;
    }
    const auto path = std::format("/proc/{}/fd", peer);
    DIR* directory = opendir(path.c_str());
    if (directory == nullptr) {
      return false;
    }
    bool authenticated = false;
    while (const dirent* entry = readdir(directory)) {
      if (entry->d_name[0] == '.') {
        continue;
      }
      struct stat info{};
      if (fstatat(dirfd(directory), entry->d_name, &info, 0) == 0
          && S_ISSOCK(info.st_mode)
          && info.st_dev == m_inputSocketDevice
          && info.st_ino == m_inputSocketInode) {
        authenticated = true;
        break;
      }
    }
    closedir(directory);
    return authenticated;
  }

  void Xwayland::applyCursor(wlr_xcursor_manager* manager) {
    if (m_wlr == nullptr || manager == nullptr || !wlr_xcursor_manager_load(manager, 1.0F)) {
      return;
    }
    wlr_xcursor* xcursor = wlr_xcursor_manager_get_xcursor(manager, "default", 1.0F);
    if (xcursor == nullptr || xcursor->image_count == 0) {
      return;
    }
    wlr_xcursor_image* image = xcursor->images[0];
    wlr_xwayland_set_cursor(
        m_wlr, wlr_xcursor_image_get_buffer(image), static_cast<int32_t>(image->hotspot_x),
        static_cast<int32_t>(image->hotspot_y)
    );
    publishXsettings();
  }

  std::unique_ptr<XwaylandUnmanaged> Xwayland::createPopup(wlr_xwayland_surface* xsurface, bool captureBlocked) {
    return std::make_unique<XwaylandUnmanaged>(
        *this, m_scene.roots.tree(SceneRoot::XwaylandUnmanaged), m_session.seat, xsurface, captureBlocked
    );
  }

  bool Xwayland::popupCaptureBlocked(const wlr_xwayland_surface& popup) const {
    // X11 popup parent links can form chains of unmanaged surfaces.
    const auto* parent = popup.parent;
    for (unsigned depth = 0; parent != nullptr && depth < 64; ++depth, parent = parent->parent) {
      if (const std::optional<bool> blocked = m_hooks.captureBlocked(parent)) {
        return *blocked;
      }
    }
    // X11 clients may omit parent information. With no reliable owner, omit
    // unmanaged surfaces whenever an X11 view is protected rather than guessing
    // from titles, focus, or client-supplied PIDs.
    return std::ranges::any_of(m_windows, [this](const auto& window) {
      return m_hooks.captureBlocked(window->xsurface()).value_or(false);
    });
  }

  bool Xwayland::keyboardAvailable() const {
    return !m_session.state.hidden() && m_layers.exclusiveKeyboard() == nullptr;
  }

  void Xwayland::forget(XwaylandWindow* window) {
    m_frameExtents->remove(window->xsurface());
    m_shapes->remove(window->xsurface());
    std::erase(m_overrideRedirectFocus, window->xsurface());
    // wlroots retires the focus record of a destroyed surface itself.
    if (m_xwmFocus == window->xsurface()) {
      setXwmFocus(nullptr);
    }
    if (m_focusRecord == window->xsurface()) {
      m_focusRecord = nullptr;
      scheduleFocusClear();
    }
    std::erase_if(m_windows, [window](const std::unique_ptr<XwaylandWindow>& entry) { return entry.get() == window; });
  }

  bool Xwayland::killClient(const wlr_xwayland_surface* xsurface) {
    xcb_connection_t* connection = m_wlr != nullptr ? wlr_xwayland_get_xwm_connection(m_wlr) : nullptr;
    // A zero resource ID targets every client's temporary retained resources.
    if (connection == nullptr
        || xsurface == nullptr
        || xsurface->xwm != m_wlr->xwm
        || xsurface->window_id == XCB_WINDOW_NONE
        || xcb_connection_has_error(connection) != 0) {
      return false;
    }
    // Keep the resource ID bound to its original client across both requests.
    xcb_grab_server(connection);
    xcb_kill_client(connection, xsurface->window_id);
    // A live client may retain resources on disconnect; a second request frees them.
    // Ordinary clients already lost the resource, so discard that request's error.
    const xcb_void_cookie_t cleanup = xcb_kill_client_checked(connection, xsurface->window_id);
    xcb_discard_reply(connection, cleanup.sequence);
    xcb_ungrab_server(connection);
    return xcb_flush(connection) > 0;
  }

  const pixman_region32_t* Xwayland::surfaceShape(wlr_surface* surface) const { return m_shapes->shape(surface); }

  wl_signal* Xwayland::shapeChanged() const { return m_shapes->changed(); }

  XwaylandFrameExtents Xwayland::frameExtents(const wlr_xwayland_surface* xsurface) const {
    return m_frameExtents->extents(xsurface);
  }

  wl_signal* Xwayland::frameExtentsChanged() const { return m_frameExtents->changed(); }

  double Xwayland::surfaceScale(wlr_surface* surface) const {
    if (!m_nativeResolution || surface == nullptr) {
      return 1.0;
    }
    const wlr_xwayland_surface* xsurface = wlr_xwayland_surface_try_from_wlr_surface(surface);
    if (xsurface == nullptr) {
      return 1.0;
    }
    const auto found = std::ranges::find(m_windows, xsurface, &XwaylandWindow::xsurface);
    return found != m_windows.end() ? (*found)->scale() : 1.0;
  }

  bool Xwayland::ownsSurface(const wlr_surface* surface) const {
    return surface != nullptr
        && surface->resource != nullptr
        && m_wlr != nullptr
        && m_wlr->server != nullptr
        && m_wlr->server->client != nullptr
        && wl_resource_get_client(surface->resource) == m_wlr->server->client;
  }

  bool Xwayland::advertiseOutputManager(const wl_client* client, const wl_global* global) const {
    return m_outputs->advertise(client, global, m_wlr->server != nullptr ? m_wlr->server->client : nullptr);
  }

  void Xwayland::refreshCaptureProtection() {
    for (const auto& window : m_windows) {
      window->refreshCaptureProtection();
    }
  }

  void Xwayland::handleOutputLayoutChange() {
    updatePrimaryOutput();
    if (!m_outputs->update()) {
      return;
    }
    for (const auto& window : m_windows) {
      window->syncGeometry();
    }
    publishXsettings();
  }

  void Xwayland::updatePrimaryOutput() {
    m_primary->setOutput(m_outputs->primaryOutput(config().general.xwaylandPrimaryOutput));
  }

  void Xwayland::setXwmFocus(wlr_xwayland_surface* xsurface) {
    m_xwmFocus = xsurface;
    m_overrideRedirectFocus.clear();
    m_focusStale = false;
  }

  void Xwayland::activateSurface(wlr_xwayland_surface* xsurface, bool activated) {
    if (activated) {
      // wlroots never records an override-redirect window.
      if (!xsurface->override_redirect) {
        m_focusRecord = xsurface;
        if (m_xwmFocus != xsurface) {
          setXwmFocus(xsurface);
        } else if (m_focusStale && m_overrideRedirectFocus.empty()) {
          // wlroots skips SetInputFocus and _NET_ACTIVE_WINDOW when its cached focus_surface already matches. Retire
          // the stale record first so the activation below re-asserts X11 focus. An open popup keeps its focus.
          wlr_xwayland_surface_activate(xsurface, false);
          m_focusStale = false;
        }
      }
      wlr_xwayland_surface_activate(xsurface, true);
      return;
    }
    wlr_xwayland_surface_activate(xsurface, false);
    if (m_xwmFocus == xsurface) {
      setXwmFocus(nullptr);
    }
    if (m_focusRecord == xsurface) {
      m_focusRecord = nullptr;
      // Retiring the record moved X core focus to PointerRoot. No native enter follows when nothing takes the
      // keyboard, so this is the only point that sees X11 lose it.
      scheduleFocusClear();
    }
  }

  void Xwayland::handleFocusIn(wlr_xwayland_surface* xsurface) {
    if (!xsurface->override_redirect) {
      // wlroots records a managed window that takes focus, so its cache is right again and no popup holds focus.
      setXwmFocus(xsurface);
    } else if (m_xwmFocus != nullptr) {
      if (std::ranges::find(m_overrideRedirectFocus, xsurface) == m_overrideRedirectFocus.end()) {
        m_overrideRedirectFocus.push_back(xsurface);
      }
      m_focusStale = true;
    }
  }

  void Xwayland::releaseOverrideRedirectFocus(const wlr_xwayland_surface* xsurface) {
    if (std::erase(m_overrideRedirectFocus, xsurface) == 0 || !m_overrideRedirectFocus.empty()) {
      return;
    }
    if (m_focusRecord != nullptr
        && m_focusRecord->surface != nullptr
        && keyboardAvailable()
        && m_session.seat.surface() == m_focusRecord->surface) {
      activateSurface(m_focusRecord, true);
    }
  }

  uint64_t Xwayland::requestXwmSync(wlr_xwayland_surface* xsurface) {
    xcb_connection_t* connection = wlr_xwayland_get_xwm_connection(m_wlr);
    if (connection == nullptr
        || connection != m_xwmSyncConnection
        || m_xwmSyncWindow == XCB_NONE
        || xcb_connection_has_error(connection) != 0) {
      kLog.error("cannot synchronize X11 window {} before presentation: XWM barrier unavailable", xsurface->window_id);
      return 0;
    }
    if (++m_xwmSyncSerial == 0) {
      ++m_xwmSyncSerial;
    }
    xcb_client_message_event_t sync{};
    sync.response_type = XCB_CLIENT_MESSAGE;
    sync.format = 32;
    sync.window = m_xwmSyncWindow;
    sync.data.data32[0] = xsurface->window_id;
    sync.data.data32[1] = static_cast<uint32_t>(m_xwmSyncSerial);
    sync.data.data32[2] = static_cast<uint32_t>(m_xwmSyncSerial >> 32);
    xcb_send_event(connection, 0, m_xwmSyncWindow, XCB_EVENT_MASK_NO_EVENT, reinterpret_cast<const char*>(&sync));
    if (xcb_flush(connection) <= 0) {
      kLog.error("cannot synchronize X11 window {} before presentation: XWM flush failed", xsurface->window_id);
      return 0;
    }
    return m_xwmSyncSerial;
  }

  void Xwayland::scheduleFocusClear() {
    if (m_focusClearTimer != nullptr) {
      // A zero Wayland timer is disarmed. One millisecond puts this on the next event-loop turn, after the current
      // dispatch returns and wl_display_run flushes the native client's keyboard enter.
      wl_event_source_timer_update(m_focusClearTimer, 1);
    }
  }

  void Xwayland::onServerStart(wl_listener* listener, void* /*data*/) {
    Xwayland* self = wl_container_of(listener, self, m_serverStart); // NOLINT(modernize-use-auto)
    self->m_xwmSyncConnection = nullptr;
    self->m_xwmSyncWindow = XCB_NONE;
    self->m_focusRecord = nullptr;
    self->setXwmFocus(nullptr);
    self->m_frameExtents->stop();
    self->m_shapes->stop();
    self->m_primary->stop();
    if (self->m_clientDestroy.link.next != nullptr) {
      wl_list_remove(&self->m_clientDestroy.link);
    }
    // This listener runs before the XWM's later client-destroy listener invalidates its XCB connection.
    wl_client_add_destroy_listener(self->m_wlr->server->client, &self->m_clientDestroy);
    // wlroots double-forks Xwayland, so its server PID is not the final peer PID. Authenticate the EIS connection
    // against possession of Xwayland's private Wayland socket, which only that launched process inherits.
    struct stat info{};
    self->m_inputSocketDevice = self->m_inputSocketInode = 0;
    if (fstat(self->m_wlr->server->wl_fd[1], &info) == 0) {
      self->m_inputSocketDevice = info.st_dev;
      self->m_inputSocketInode = info.st_ino;
    }
    wlr_xwayland_set_seat(self->m_wlr, self->m_session.seat.seat());
  }

  void Xwayland::onClientDestroy(wl_listener* listener, void* /*data*/) {
    Xwayland* self = wl_container_of(listener, self, m_clientDestroy); // NOLINT(modernize-use-auto)
    wl_list_remove(&self->m_clientDestroy.link);
    self->m_clientDestroy.link = {};
    self->m_xwmSyncConnection = nullptr;
    self->m_xwmSyncWindow = XCB_NONE;
    self->m_focusRecord = nullptr;
    self->setXwmFocus(nullptr);
    self->m_frameExtents->stop();
    self->m_shapes->stop();
    self->m_primary->stop();
  }

  bool Xwayland::onXEvent(wlr_xwayland* xwayland, xcb_generic_event_t* event) {
    auto* self = static_cast<Xwayland*>(xwayland->data);
    const uint8_t type = event->response_type & 0x7f;
    if (self->m_xwmSyncWindow != XCB_NONE) {
      if (type == XCB_CREATE_NOTIFY
          && reinterpret_cast<const xcb_create_notify_event_t*>(event)->window == self->m_xwmSyncWindow) {
        return true;
      }
      if (type == XCB_CLIENT_MESSAGE) {
        const auto* message = reinterpret_cast<const xcb_client_message_event_t*>(event);
        if (message->window == self->m_xwmSyncWindow) {
          if (message->format == 32 && message->type == XCB_ATOM_NONE) {
            const uint64_t serial = message->data.data32[1] | (uint64_t{message->data.data32[2]} << 32);
            const auto window = std::ranges::find(
                self->m_windows, message->data.data32[0],
                [](const std::unique_ptr<XwaylandWindow>& candidate) { return candidate->xsurface()->window_id; }
            );
            if (serial != 0 && window != self->m_windows.end()) {
              (*window)->handleXwmSync(serial);
            }
          }
          return true;
        }
      }
    }
    self->m_frameExtents->handleEvent(event);
    return self->m_primary->handleEvent(event) || self->m_shapes->handleEvent(event);
  }

  void Xwayland::onReady(wl_listener* listener, void* /*data*/) {
    Xwayland* self = wl_container_of(listener, self, m_ready); // NOLINT(modernize-use-auto)
    self->handleReady();
  }

  void Xwayland::onNewSurface(wl_listener* listener, void* data) {
    Xwayland* self = wl_container_of(listener, self, m_newSurface); // NOLINT(modernize-use-auto)
    self->handleNewSurface(static_cast<wlr_xwayland_surface*>(data));
  }

  void Xwayland::onKeyboardFocusChange(wl_listener* listener, void* data) {
    Xwayland* self = wl_container_of(listener, self, m_keyboardFocusChange); // NOLINT(modernize-use-auto)
    self->handleKeyboardFocusChange(data);
  }

  int Xwayland::onSelectionRefreshTimer(void* data) {
    auto* self = static_cast<Xwayland*>(data);
    wlr_seat* seat = self->m_session.seat.seat();
    if (seat->keyboard_state.focused_surface == nullptr
        || wlr_xwayland_surface_try_from_wlr_surface(seat->keyboard_state.focused_surface) == nullptr
        || self->m_wlr->xwm == nullptr) {
      return 0;
    }
    // Wine reads targets on notification, including while unfocused when wlroots denies the read. Rebinding the
    // same seat republishes native selections after activation without replacing X11-owned sources.
    wlr_xwayland_set_seat(self->m_wlr, seat);
    return 0;
  }

  int Xwayland::onFocusClearTimer(void* data) {
    auto* self = static_cast<Xwayland*>(data);
    // An empty seat has left X11 too once the XWM has retired its focus record: nothing is left to hold an X11
    // keyboard grab, and PointerRoot would keep X11 clients believing they still own input. While the record
    // stands, a window is only between two roles and takes real X focus back.
    wlr_surface* focused = self->m_session.seat.surface();
    const bool leftXwayland = focused != nullptr ? wlr_xwayland_surface_try_from_wlr_surface(focused) == nullptr
                                                 : self->m_focusRecord == nullptr;
    if (leftXwayland) {
      self->clearFocus();
    }
    return 0;
  }

  void Xwayland::handleReady() {
    m_xwmSyncConnection = wlr_xwayland_get_xwm_connection(m_wlr);
    if (m_xwmSyncConnection != nullptr) {
      const xcb_screen_iterator_t screens = xcb_setup_roots_iterator(xcb_get_setup(m_xwmSyncConnection));
      if (screens.rem != 0) {
        m_xwmSyncWindow = xcb_generate_id(m_xwmSyncConnection);
        xcb_create_window(
            m_xwmSyncConnection, 0, m_xwmSyncWindow, screens.data->root, -1, -1, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_ONLY,
            XCB_COPY_FROM_PARENT, 0, nullptr
        );
        xcb_flush(m_xwmSyncConnection);
      }
    }
    if (m_xwmSyncWindow == XCB_NONE) {
      kLog.error("could not create the XWM presentation barrier window");
    }
    updatePrimaryOutput();
    m_primary->start(m_wlr);
    m_shapes->start(m_wlr);
    const auto atoms = resolveAtoms<6>(
        m_wlr->display_name,
        {"_NET_ACTIVE_WINDOW", "_XSETTINGS_S0", "_XSETTINGS_SETTINGS", "MANAGER", "_GTK_FRAME_EXTENTS", "_NET_WM_ICON"}
    );
    m_frameExtents->start(m_wlr, atoms[4]);
    m_netActiveWindow = atoms[0];
    if (m_netActiveWindow == XCB_ATOM_NONE) {
      kLog.warn("could not resolve _NET_ACTIVE_WINDOW");
    }
    m_netWmIcon = atoms[5];
    if (m_netWmIcon == XCB_ATOM_NONE) {
      kLog.warn("could not resolve _NET_WM_ICON");
    }
    if (m_xsettingsEnabled) {
      if (std::ranges::contains(std::span(atoms).subspan(1, 3), static_cast<xcb_atom_t>(XCB_ATOM_NONE))) {
        kLog.warn("could not resolve the XSETTINGS atoms");
      } else {
        m_xsettingsSettingsAtom = atoms[2];
        startXsettings(atoms[1], atoms[3]);
      }
    }
    kLog.info("Xwayland ready on DISPLAY={}", m_wlr->display_name);
  }

  void Xwayland::handleNewSurface(wlr_xwayland_surface* xsurface) {
    m_frameExtents->add(xsurface);
    m_shapes->add(xsurface);
    m_windows.push_back(std::make_unique<XwaylandWindow>(*this, xsurface));
  }

  void Xwayland::handleKeyboardFocusChange(void* data) {
    auto* event = static_cast<wlr_seat_keyboard_focus_change_event*>(data);
    if (event->new_surface == nullptr
        || wlr_xwayland_surface_try_from_wlr_surface(event->new_surface) == nullptr
        || (event->old_surface != nullptr && wlr_xwayland_surface_try_from_wlr_surface(event->old_surface) != nullptr)
        || m_selectionRefreshTimer == nullptr) {
      return;
    }
    // Unmanaged X11 windows can activate after entering the seat. Wait until this dispatch has completed.
    wl_event_source_timer_update(m_selectionRefreshTimer, 1);
  }

  void Xwayland::clearFocus() {
    xcb_connection_t* connection = wlr_xwayland_get_xwm_connection(m_wlr);
    if (connection == nullptr) {
      return;
    }
    // Retire whatever wlroots still records, which can be a window the client focused itself, so the next activation
    // is not skipped as redundant. This takes X focus from any popup as well.
    if (m_xwmFocus != nullptr) {
      wlr_xwayland_surface_activate(m_xwmFocus, false);
      setXwmFocus(nullptr);
    }
    constexpr xcb_window_t kNoWindow = XCB_WINDOW_NONE;
    // Clearing _NET_ACTIVE_WINDOW alone is not enough: an X11 launcher keeps claiming controller input while X core
    // focus stays at PointerRoot.
    xcb_set_input_focus(connection, XCB_INPUT_FOCUS_NONE, kNoWindow, XCB_CURRENT_TIME);
    if (m_netActiveWindow != XCB_ATOM_NONE) {
      xcb_screen_iterator_t screens = xcb_setup_roots_iterator(xcb_get_setup(connection));
      if (screens.rem != 0) {
        xcb_change_property(
            connection, XCB_PROP_MODE_REPLACE, screens.data->root, m_netActiveWindow, XCB_ATOM_WINDOW, 32, 1, &kNoWindow
        );
      }
    }
    xcb_flush(connection);
  }

  Xwayland::WmIconProperty Xwayland::readWmIcon(const wlr_xwayland_surface* xsurface) const {
    WmIconProperty property;
    xcb_connection_t* connection = wlr_xwayland_get_xwm_connection(m_wlr);
    if (connection == nullptr || m_netWmIcon == XCB_ATOM_NONE) {
      return property;
    }
    const xcb_get_property_cookie_t cookie =
        xcb_get_property(connection, 0, xsurface->window_id, m_netWmIcon, XCB_ATOM_CARDINAL, 0, kMaxWmIconWords);
    property.reply.reset(xcb_get_property_reply(connection, cookie, nullptr));
    const xcb_get_property_reply_t* reply = property.reply.get();
    if (reply != nullptr && reply->type == XCB_ATOM_CARDINAL && reply->format == 32) {
      property.values = std::span(
          static_cast<const uint32_t*>(xcb_get_property_value(reply)),
          static_cast<size_t>(xcb_get_property_value_length(reply)) / sizeof(uint32_t)
      );
    }
    return property;
  }

  void Xwayland::startXsettings(uint32_t selectionAtom, uint32_t managerAtom) {
    xcb_connection_t* connection = wlr_xwayland_get_xwm_connection(m_wlr);
    if (connection == nullptr) {
      return;
    }
    xcb_screen_iterator_t screens = xcb_setup_roots_iterator(xcb_get_setup(connection));
    if (screens.rem == 0) {
      return;
    }
    const xcb_window_t root = screens.data->root;
    m_xsettingsConnection = connection;
    m_xsettingsWindow = xcb_generate_id(connection);
    m_xsettingsSerial = 0;
    xcb_create_window(
        connection, 0, m_xsettingsWindow, root, -1, -1, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_ONLY, XCB_COPY_FROM_PARENT, 0,
        nullptr
    );
    // The property exists before the selection is announced, so a client reacting to MANAGER finds it.
    m_xsettings = {};
    publishXsettings();
    xcb_set_selection_owner(connection, m_xsettingsWindow, selectionAtom, XCB_CURRENT_TIME);
    xcb_client_message_event_t manager{};
    manager.response_type = XCB_CLIENT_MESSAGE;
    manager.format = 32;
    manager.window = root;
    manager.type = managerAtom;
    manager.data.data32[0] = XCB_CURRENT_TIME;
    manager.data.data32[1] = selectionAtom;
    manager.data.data32[2] = m_xsettingsWindow;
    xcb_send_event(connection, 0, root, XCB_EVENT_MASK_STRUCTURE_NOTIFY, reinterpret_cast<const char*>(&manager));
    xcb_flush(connection);
  }

  bool Xwayland::setXsettingsAppearance(XsettingsAppearance appearance) {
    if (!m_xsettingsEnabled) {
      return false;
    }
    // The desktop can publish before the first X11 client starts the lazy server (protocol/xwayland_xsettings).
    m_xsettingsAppearance = std::move(appearance);
    publishXsettings();
    return true;
  }

  void Xwayland::publishXsettings() {
    xcb_connection_t* connection = m_wlr != nullptr ? wlr_xwayland_get_xwm_connection(m_wlr) : nullptr;
    if (connection == nullptr || connection != m_xsettingsConnection) {
      return;
    }
    const InputConfig::Cursor& cursor = config().input.cursor;
    XsettingsValues values = xsettingsFor(m_outputs->scale(), cursor.theme, cursor.size);
    values.appearance = m_xsettingsAppearance;
    if (m_xsettingsSerial != 0 && values == m_xsettings) {
      return;
    }
    m_xsettings = std::move(values);
    ++m_xsettingsSerial;
    const std::vector<uint8_t> data = encodeXsettings(m_xsettingsSerial, m_xsettings);
    xcb_change_property(
        connection, XCB_PROP_MODE_REPLACE, m_xsettingsWindow, m_xsettingsSettingsAtom, m_xsettingsSettingsAtom, 8,
        static_cast<uint32_t>(data.size()), data.data()
    );
    xcb_flush(connection);
    kLog.debug(
        "XSETTINGS {}: scale {} unscaled DPI {} Xft/DPI {}", m_xsettingsSerial, m_xsettings.windowScalingFactor,
        m_xsettings.unscaledDpi, m_xsettings.xftDpi
    );
  }

} // namespace umbriel
