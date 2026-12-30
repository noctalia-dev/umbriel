#pragma once

#include "core/session_context.h"
#include "scene/scene_context.h"
#include "xwayland/outputs.h"
#include "xwayland/xsettings.h"
#include "xwayland/xwayland_extents.h"

#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <pixman.h>
#include <span>
#include <string>
#include <sys/types.h>
#include <vector>
#include <wayland-server-core.h>
#include <xcb/xcb.h>

struct wl_client;
struct wl_global;
struct wlr_compositor;
struct wlr_surface;
struct wlr_xcursor_manager;
struct wlr_xwayland;
struct wlr_xwayland_surface;
struct wlr_xwayland_surface_configure_event;
struct xcb_connection_t;

namespace umbriel {

  class LayerSurfaces;
  class XwaylandWindow;
  class XwaylandUnmanaged;
  class XwaylandFrameExtentsTracker;
  class XwaylandShapes;
  class XwaylandPrimary;

  // Configure the window as the client asked; fields the request leaves out keep their current value.
  void grantConfigureRequest(wlr_xwayland_surface* xsurface, const wlr_xwayland_surface_configure_event* event);

  // The wlroots Xwayland server. It starts lazily: the X display socket exists from construction, and the Xwayland
  // process spawns when the first X client connects. Every X11 window it announces gets an XwaylandWindow.
  class Xwayland {
  public:
    struct Hooks {
      // A window that is no popup got its Wayland surface: build its shell role, which takes the window on.
      std::function<void(XwaylandWindow&)> manage;
      // Whether captures leave out the managed window of this X11 surface; empty when it has none.
      std::function<std::optional<bool>(const wlr_xwayland_surface*)> captureBlocked;
      // A popup gave up the keyboard, which `surface` still holds.
      std::function<void(wlr_surface* surface)> keyboardReleased;
    };

    Xwayland(
        wl_display* display, wlr_compositor* compositor, SceneContext scene, SessionContext session,
        const LayerSurfaces& layers, Hooks hooks
    );
    ~Xwayland();

    Xwayland(const Xwayland&) = delete;
    Xwayland& operator=(const Xwayland&) = delete;

    // False when wlroots could not create the server; the caller drops the object.
    bool available() const { return m_wlr != nullptr; }
    // The value children get as DISPLAY.
    const char* displayName() const;
    [[nodiscard]] bool setInputSocket(int fd);
    bool authenticateInputPeer(pid_t peer) const;
    // The cursor X clients see over their windows until they set their own. The buffer belongs to `manager`, so this
    // must run again before a replaced manager is destroyed. Also republishes the cursor theme in XSETTINGS.
    void applyCursor(wlr_xcursor_manager* manager);
    [[nodiscard]] bool setXsettingsAppearance(XsettingsAppearance appearance);
    // Disconnect the owning X11 client and destroy its resources, including windows retained after client exit.
    [[nodiscard]] bool killClient(const wlr_xwayland_surface* xsurface);
    // A popup of an announced window, drawn above every managed one.
    std::unique_ptr<XwaylandUnmanaged> createPopup(wlr_xwayland_surface* xsurface, bool captureBlocked);
    // Offers a window that is no popup to whoever manages windows.
    void offerManaged(XwaylandWindow& window) const { m_hooks.manage(window); }
    // Whether captures leave out a popup along with the window it belongs to.
    bool popupCaptureBlocked(const wlr_xwayland_surface& popup) const;
    void popupReleasedKeyboard(wlr_surface* surface) const { m_hooks.keyboardReleased(surface); }
    // The session is shown and no layer surface holds the keyboard exclusively.
    bool keyboardAvailable() const;
    // Called by a window whose X11 surface was destroyed; deletes it.
    void forget(XwaylandWindow* window);
    // Mapping between layout and X coordinates.
    const XwaylandOutputs& outputs() const { return *m_outputs; }
    // X pixels per layout unit in `surface`: the scale its X11 window is drawn at. 1 for every other surface.
    double surfaceScale(wlr_surface* surface) const;
    // Bounding shape in X surface-local coordinates. NULL means unshaped; an empty region cuts all pixels away.
    // A new surface remains empty until its initial asynchronous query completes.
    const pixman_region32_t* surfaceShape(wlr_surface* surface) const;
    // Emits wlr_surface* after a bounding-shape query or removal changes its rendering mask.
    wl_signal* shapeChanged() const;
    // Client-side drop-shadow margins from _GTK_FRAME_EXTENTS in X11 pixels.
    XwaylandFrameExtents frameExtents(const wlr_xwayland_surface* xsurface) const;
    // Emits wlr_surface* when a window's _GTK_FRAME_EXTENTS changes.
    wl_signal* frameExtentsChanged() const;
    // Cursor surfaces have no wlr_xwayland_surface role. Identify them by the
    // Wayland client owned by this Xwayland server instead.
    bool ownsSurface(const wlr_surface* surface) const;
    // Whether an xdg-output manager global may be advertised to `client`.
    bool advertiseOutputManager(const wl_client* client, const wl_global* global) const;
    // Republishes the X screen and moves every X11 window to match it.
    void handleOutputLayoutChange();
    void refreshCaptureProtection();
    // Resolves the configured primary monitor after a reload or output change.
    void updatePrimaryOutput();
    // Completes through the XWM event stream after earlier X geometry events have been dispatched. Zero means failure.
    [[nodiscard]] uint64_t requestXwmSync(wlr_xwayland_surface* xsurface);
    // An Xwayland surface just yielded the keyboard, to a native Wayland client or to nothing. Clear both X focus
    // channels after the Wayland enter has reached the client, so a native client holds keyboard focus before X11
    // loses it.
    void scheduleFocusClear();
    // Every wlr_xwayland_surface_activate call goes through here so the XWM focus record can be mirrored: wlroots
    // parks X core focus at PointerRoot when the record is retired, and keeps the record private.
    void activateSurface(wlr_xwayland_surface* xsurface, bool activated);
    // An X11 window took X core focus. wlroots does not record an override-redirect one, so its record goes stale.
    void handleFocusIn(wlr_xwayland_surface* xsurface);
    // An X11 window left the screen. Once no override-redirect window that claimed X focus is left, the managed window
    // with seat keyboard focus takes it back.
    void releaseOverrideRedirectFocus(const wlr_xwayland_surface* xsurface);
    // The window's _NET_WM_ICON as the X server returned it, read with a synchronous round trip on the XWM connection
    // and capped at kMaxWmIconWords, so a huge property costs bounded work. `values` points into `reply` and is empty
    // when the property is missing or not CARDINAL/32.
    struct WmIconProperty {
      std::unique_ptr<xcb_get_property_reply_t, decltype(&std::free)> reply{nullptr, &std::free};
      std::span<const uint32_t> values;
    };
    // 2 MiB: a 512x512 image plus the usual smaller sizes. An image the cap cuts off is dropped by parseWmIcon.
    static constexpr uint32_t kMaxWmIconWords = 512U * 1024U;
    WmIconProperty readWmIcon(const wlr_xwayland_surface* xsurface) const;

  private:
    static void onServerStart(wl_listener* listener, void* data);
    static void onClientDestroy(wl_listener* listener, void* data);
    static bool onXEvent(wlr_xwayland* xwayland, xcb_generic_event_t* event);
    static void onReady(wl_listener* listener, void* data);
    static void onNewSurface(wl_listener* listener, void* data);
    static void onKeyboardFocusChange(wl_listener* listener, void* data);
    static int onSelectionRefreshTimer(void* data);
    static int onFocusClearTimer(void* data);
    void handleReady();
    void handleNewSurface(wlr_xwayland_surface* xsurface);
    void handleKeyboardFocusChange(void* data);
    void clearFocus();
    // Mirrors a change of the XWM focus record, which moves X core focus and so ends any popup's claim on it.
    void setXwmFocus(wlr_xwayland_surface* xsurface);
    // Owns the XSETTINGS selection of the running Xwayland and publishes the current settings in it.
    void startXsettings(uint32_t selectionAtom, uint32_t managerAtom);
    // Rewrites the settings property when the values announced to X11 clients changed.
    void publishXsettings();

    SceneContext m_scene;
    SessionContext m_session;
    const LayerSurfaces& m_layers;
    Hooks m_hooks;
    wlr_xwayland* m_wlr = nullptr;
    bool m_nativeResolution = false;
    bool m_xsettingsEnabled = true;
    std::optional<std::string> m_inheritedEiSocket;
    bool m_ownsEiSocketEnvironment = false;
    uint64_t m_inputSocketDevice = 0;
    uint64_t m_inputSocketInode = 0;
    std::unique_ptr<XwaylandOutputs> m_outputs;
    std::unique_ptr<XwaylandFrameExtentsTracker> m_frameExtents;
    std::unique_ptr<XwaylandShapes> m_shapes;
    std::unique_ptr<XwaylandPrimary> m_primary;
    std::vector<std::unique_ptr<XwaylandWindow>> m_windows;
    // The barrier window uses the current XWM connection and does not keep the lazy server alive.
    xcb_connection_t* m_xwmSyncConnection = nullptr;
    uint32_t m_xwmSyncWindow = 0;
    // Unique across wrappers, remaps, and lazy-server restarts, so stale replies cannot reveal another map.
    uint64_t m_xwmSyncSerial = 0;
    uint32_t m_netActiveWindow = 0;
    uint32_t m_netWmIcon = 0;
    // The XSETTINGS manager lives on the window manager's connection, so it neither keeps the lazy Xwayland running
    // nor outlives it. `m_xsettingsConnection` tells whether the window belongs to the current Xwayland.
    xcb_connection_t* m_xsettingsConnection = nullptr;
    uint32_t m_xsettingsWindow = 0;
    uint32_t m_xsettingsSettingsAtom = 0;
    uint32_t m_xsettingsSerial = 0;
    XsettingsAppearance m_xsettingsAppearance;
    XsettingsValues m_xsettings;
    wl_event_source* m_focusClearTimer = nullptr;
    // The managed surface the compositor last activated.
    wlr_xwayland_surface* m_focusRecord = nullptr;
    // The surface wlroots itself records as focused. It differs from m_focusRecord after a client moves focus between
    // its own managed windows.
    wlr_xwayland_surface* m_xwmFocus = nullptr;
    // Mapped override-redirect surfaces that claimed X core focus while m_xwmFocus stood.
    std::vector<const wlr_xwayland_surface*> m_overrideRedirectFocus;
    // Set when an override-redirect window took X core focus behind wlroots's cached focus record.
    bool m_focusStale = false;
    wl_event_source* m_selectionRefreshTimer = nullptr;
    wl_listener m_serverStart{};
    wl_listener m_clientDestroy{};
    wl_listener m_ready{};
    wl_listener m_newSurface{};
    wl_listener m_keyboardFocusChange{};
  };

} // namespace umbriel
