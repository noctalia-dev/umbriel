#pragma once

#include "view/floating.h"
#include "view/shell_role.h"
#include "xwayland/managed_geometry.h"

struct wlr_xwayland_surface;
struct wlr_xwayland_surface_configure_event;

namespace umbriel {

  class FocusManager;
  class Overview;
  class Xwayland;
  class XwaylandWindow;
  struct ViewGrabHooks;

  // A managed X11 window. The compositor positions it: the X server must know where the window is on screen, because
  // override-redirect menus place themselves relative to it.
  class XwaylandRole final : public ShellRole {
  public:
    XwaylandRole(
        View& view, StateEvents& events, FocusManager& focus, Overview& overview, const ViewGrabHooks& grab,
        XwaylandWindow& window
    );

    void connect() override;
    void unlink() override;
    XwaylandRole* xwayland() override { return this; }
    const XwaylandRole* xwayland() const override { return this; }
    wlr_xwayland_surface* xsurface() const { return m_xsurface; }
    const Xwayland& server() const { return m_xwayland; }

    wlr_scene_tree* createTree(wlr_scene_tree* parent) override;
    void setTree(wlr_scene_tree* tree) override;
    void createMirror(wlr_scene_tree* parent) override;

    wlr_surface* surface() const override;
    const pixman_region32_t* shape(wlr_surface* surface) const override;
    float opacity() const override;
    const char* title() const override;
    const char* appId() const override;
    pid_t pid() const override;
    wlr_surface* parentSurface() const override;
    bool parentRequested() const override;
    void forEachSurface(SurfaceIterator iterator, void* data) const override;

    bool scheduledFullscreen() const override { return m_state.fullscreen; }
    bool currentFullscreen() const override { return m_state.fullscreen; }
    bool scheduledMaximized() const override { return m_state.maximized; }
    bool currentMaximized() const override { return m_state.maximized; }
    bool scheduledActivated() const override { return m_state.activated; }
    bool requestedFullscreen() const override;
    bool requestedMaximized() const override;
    SurfaceSize scheduledSize() const override;
    SurfaceSize currentSize() const override;
    wlr_box geometry() const override;
    SizeHints sizeHints() const override;
    bool acceptsKeyboardFocus() const override;
    bool looksTiled() const override;

    void setWindowedFullscreen(bool windowed) override;
    void setFullscreen(bool fullscreen) override;
    void setMaximized(bool maximized) override;
    void setActivated(bool activated) override;
    void reclaimFocus() override;
    void setMinimized(bool minimized) override;
    void close() override;
    [[nodiscard]] std::expected<void, std::string> kill() override;
    std::uint32_t configureSize(int width, int height) override;
    void adoptScheduledSize(int width, int height) override;
    void reassert() override;
    void placementChanged() override { syncConfigure(); }

    bool passiveUtility() const override;
    bool positionedUtility() const override;
    // Where the client put a tool relative to its owner, kept even when an output edge constrains the tool.
    FloatingPoint utilityOffset() const { return m_utilityOffset; }
    void updateUtilityOffset(const wlr_xwayland_surface_configure_event* request = nullptr);
    void placeAtClientPosition();
    bool wantsAttention() const override;
    // EWMH: the window manager removes DEMANDS_ATTENTION once the window has been activated.
    void withdrawAttention() override;

    // The client's shadow margins, or none while either fullscreen mode is on or when they do not fit the surface.
    XwaylandFrameExtents frameExtents() const;
    double scale() const { return m_geometry.scale(); }
    int toLayout(int length) const { return m_geometry.toLayout(length); }
    // Draws the window's surface at `scale` X pixels per layout unit.
    void applyScale(double scale);
    // Reproject the bounding shape after a buffer crop, scale, commit, or ShapeNotify.
    void syncShape();
    // Tell the X server where the window is. Deduplicated, so animation frames cost nothing.
    void syncConfigure();
    // The compositor sizes the window no longer; it returns to the size of its client.
    void releaseSize() { m_geometry.schedule({}); }

  private:
    static void onRequestMove(wl_listener* listener, void* data);
    static void onRequestResize(wl_listener* listener, void* data);
    static void onRequestMaximize(wl_listener* listener, void* data);
    static void onRequestMinimize(wl_listener* listener, void* data);
    static void onRequestFullscreen(wl_listener* listener, void* data);
    static void onRequestConfigure(wl_listener* listener, void* data);
    static void onRequestActivate(wl_listener* listener, void* data);
    static void onRequestDemandsAttention(wl_listener* listener, void* data);
    static void onSetParent(wl_listener* listener, void* data);
    static void onSetTitle(wl_listener* listener, void* data);
    static void onSetClass(wl_listener* listener, void* data);
    static void onSetHints(wl_listener* listener, void* data);
    static void onSetDecorations(wl_listener* listener, void* data);
    static void onSetOpacity(wl_listener* listener, void* data);
    static void onSetIcon(wl_listener* listener, void* data);
    static void onShapeChanged(wl_listener* listener, void* data);
    static void onFrameExtentsChanged(wl_listener* listener, void* data);

    // The X screen moved relative to the layout: send the window its geometry again.
    void resync();
    void associationEnded();
    void handleRequestConfigure(const wlr_xwayland_surface_configure_event& event);
    void handleRequestActivate();
    void handleAttention();
    void handleFrameExtentsChanged();
    void syncOpacity();
    // How the window's output maps into X coordinates.
    XwaylandRegion region() const;

    XwaylandWindow& m_window;
    ManagedXwaylandGeometry& m_geometry;
    Xwayland& m_xwayland;
    FocusManager& m_focus;
    Overview& m_overview;
    const ViewGrabHooks& m_grab;
    wlr_xwayland_surface* m_xsurface;
    // The state last sent, which X11 has no configure acknowledgement to read back from.
    struct {
      bool fullscreen = false;
      bool maximized = false;
      bool activated = false;
    } m_state;
    FloatingPoint m_utilityOffset;

    wl_listener m_requestMove{};
    wl_listener m_requestResize{};
    wl_listener m_requestMaximize{};
    wl_listener m_requestMinimize{};
    wl_listener m_requestFullscreen{};
    wl_listener m_requestConfigure{};
    wl_listener m_requestActivate{};
    wl_listener m_requestDemandsAttention{};
    wl_listener m_setParent{};
    wl_listener m_setTitle{};
    wl_listener m_setClass{};
    wl_listener m_setHints{};
    wl_listener m_setDecorations{};
    wl_listener m_setOpacity{};
    wl_listener m_setIcon{};
    wl_listener m_shapeChanged{};
    wl_listener m_frameExtentsChanged{};
  };

} // namespace umbriel
