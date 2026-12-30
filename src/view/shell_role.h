#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <pixman.h>
#include <string>
#include <sys/types.h>
#include <wayland-server-core.h>

extern "C" {
#include <wlr/util/box.h>
}

struct wlr_scene_tree;
struct wlr_surface;
struct wlr_xdg_toplevel;

namespace umbriel {

  class StateEvents;
  class View;
  class XwaylandRole;
  struct SizeHints;

  struct SurfaceSize {
    int width = 0;
    int height = 0;
  };

  // The shell role behind a window: its client-side identity, the requests it makes, and the state it is configured
  // to. For xdg toplevels `scheduled` is what the next configure carries and `current` what the client acknowledged; an
  // X11 window has no acknowledgement, so both read the state last sent to it.
  class ShellRole {
  public:
    ShellRole(View& view, StateEvents& events) : m_view(view), m_events(events) {}
    virtual ~ShellRole() = default;

    ShellRole(const ShellRole&) = delete;
    ShellRole& operator=(const ShellRole&) = delete;

    // Hears the surface map and unmap. Runs before the scene tree exists, so that a window unmaps before wlroots
    // disables its surfaces, which the close snapshot copies.
    void connectSurface();
    // Hears commits and every request. Runs once the window can answer them.
    virtual void connect();
    // Stops listening and takes the window off the role. The one way out, whether the role or the window goes first.
    virtual void unlink();

    // Exactly one of these answers.
    virtual wlr_xdg_toplevel* toplevel() const { return nullptr; }
    virtual XwaylandRole* xwayland() { return nullptr; }
    virtual const XwaylandRole* xwayland() const { return nullptr; }

    // The tree drawing the role's surfaces under `parent`, whose direct child is the root surface's subsurface tree.
    virtual wlr_scene_tree* createTree(wlr_scene_tree* parent) = 0;
    // Makes `tree`, which carries the window's tag, reachable from the role's surface.
    virtual void setTree(wlr_scene_tree* tree) = 0;
    // The same surfaces drawn once more, for captures.
    virtual void createMirror(wlr_scene_tree* parent) = 0;

    virtual wlr_surface* surface() const = 0;
    // The client's bounding shape for `surface`, or null when it has none.
    virtual const pixman_region32_t* shape(wlr_surface* /*surface*/) const { return nullptr; }
    // Opacity the client asks for on the whole window.
    virtual float opacity() const { return 1.0F; }
    // Null when the client has not set one. X11 windows report their WM_CLASS class as the app id.
    virtual const char* title() const = 0;
    virtual const char* appId() const = 0;
    // The pid of the application process, or -1 when it is unknown (an X11 client that sets no _NET_WM_PID).
    virtual pid_t pid() const = 0;
    // The sandbox engine of the wp_security_context_v1 this window's client connected through; unset outside one and
    // for X11 windows.
    const std::optional<std::string>& sandboxEngine() const { return m_sandboxEngine; }
    // The root surface of the window the client named as this one's parent, mapped or not.
    virtual wlr_surface* parentSurface() const = 0;
    virtual bool parentRequested() const = 0;
    using SurfaceIterator = void (*)(wlr_surface* surface, int sx, int sy, void* data);
    // Every surface of the window, and every xdg popup surface under it (X11 menus are separate windows).
    virtual void forEachSurface(SurfaceIterator iterator, void* data) const = 0;
    virtual void forEachPopupSurface(SurfaceIterator /*iterator*/, void* /*data*/) const {}

    virtual bool scheduledFullscreen() const = 0;
    virtual bool currentFullscreen() const = 0;
    virtual bool scheduledMaximized() const = 0;
    virtual bool currentMaximized() const = 0;
    virtual bool scheduledActivated() const = 0;
    // The client's side of the state, which the compositor may decline.
    virtual bool requestedFullscreen() const = 0;
    virtual bool requestedMaximized() const = 0;
    // The size the compositor last configured (0 before any configure), and the size the client last committed to.
    virtual SurfaceSize scheduledSize() const = 0;
    virtual SurfaceSize currentSize() const = 0;
    // The client's window geometry in surface-local coordinates.
    virtual wlr_box geometry() const = 0;
    virtual SizeHints sizeHints() const = 0;
    virtual bool acceptsKeyboardFocus() const { return true; }
    // A window without a parent or dialog-like X11 window type opens tiled unless it has a fixed size and does not
    // request fullscreen.
    virtual bool looksTiled() const = 0;
    // A utility window transient for another window whose WM_HINTS refuse keyboard input, such as a completion list. It
    // never takes the keyboard from its parent and opens where its client placed it.
    virtual bool passiveUtility() const { return false; }
    // A client-positioned, fixed-size tool that follows its owner.
    virtual bool positionedUtility() const { return false; }
    // WM_HINTS urgency or _NET_WM_STATE_DEMANDS_ATTENTION.
    virtual bool wantsAttention() const { return false; }

    // The client's state says fullscreen while the compositor treats the window as windowed, so a video can fill a
    // tile. scheduledFullscreen() and currentFullscreen() hide it.
    bool windowedFullscreen() const { return m_windowedFullscreen; }
    virtual void setWindowedFullscreen(bool windowed) = 0;

    virtual void setFullscreen(bool fullscreen) = 0;
    virtual void setMaximized(bool maximized) = 0;
    virtual void setActivated(bool activated) = 0;
    // Take keyboard focus back for a window that stayed activated while something else held it.
    virtual void reclaimFocus() {}
    // The window was focused, which answers its request for attention.
    virtual void withdrawAttention() {}
    virtual void setTiled(std::uint32_t /*edges*/) {}
    virtual void setMinimized(bool /*minimized*/) {}
    // Tell the client whether it can be minimized.
    virtual void offerMinimize(bool /*offered*/) {}
    // Tell the client nothing of it is visible, so it can stop drawing and animating; a no-op for X11 windows.
    virtual void setSuspended(bool /*suspended*/) {}
    // True once the client has been sent the suspended state; always false for X11 windows and xdg clients older than
    // version 6, which cannot receive it.
    virtual bool suspended() const { return false; }
    virtual void close() = 0;
    [[nodiscard]] virtual std::expected<void, std::string> kill() = 0;

    // Leaves windowed fullscreen, so that a remap starts plain.
    virtual void windowUnmapped();

    // The first commit has arrived and the role can be configured.
    virtual bool initialized() const { return true; }
    virtual bool openingConfigurePending() const { return false; }
    // Send a size configure and return its serial; X11 configures carry none and return 0.
    virtual std::uint32_t configureSize(int width, int height) = 0;
    // Take a size the client chose as the scheduled one, without sending a configure.
    virtual void adoptScheduledSize(int width, int height) = 0;
    // Resend the current state, answering a client request the compositor declined.
    virtual void reassert() = 0;
    // True while the latest configure is still queued, or sent but not yet acknowledged and committed. Always false
    // for X11 windows, which acknowledge nothing.
    virtual bool configureOutstanding() const { return false; }
    // The serial of a configure still on its way to being acknowledged.
    virtual std::optional<std::uint32_t> outstandingSerial() const { return std::nullopt; }
    // True once the latest configure has been sent and acknowledged, whether or not a commit has applied it yet.
    virtual bool configureAcknowledged() const { return true; }
    virtual bool configureSettled(std::uint32_t /*serial*/) const { return true; }
    virtual std::uint32_t committedSerial() const { return 0; }
    // Publish a window that moved to the client, for roles that learn where they are.
    virtual void placementChanged() {}

  protected:
    void windowsChanged() const;

    View& m_view;
    StateEvents& m_events;
    std::optional<std::string> m_sandboxEngine;
    bool m_windowedFullscreen = false;

  private:
    static void onMap(wl_listener* listener, void* data);
    static void onUnmap(wl_listener* listener, void* data);
    static void onCommit(wl_listener* listener, void* data);

    wl_listener m_map{};
    wl_listener m_unmap{};
    wl_listener m_commit{};
  };

} // namespace umbriel
