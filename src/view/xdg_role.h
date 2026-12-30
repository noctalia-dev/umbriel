#pragma once

#include "view/shell_role.h"

#include <functional>

struct wl_client;
struct wlr_security_context_v1_state;
struct wlr_xdg_dialog_v1;

namespace umbriel {

  class ClientFrames;
  struct ViewGrabHooks;

  // An xdg toplevel: configures and their acknowledgement, and the state its client asks for.
  class XdgRole final : public ShellRole {
  public:
    XdgRole(
        View& view, StateEvents& events, ClientFrames& frames, const ViewGrabHooks& grab,
        const std::function<const wlr_security_context_v1_state*(const wl_client*)>& securityContext,
        wlr_xdg_toplevel* toplevel
    );

    void connect() override;
    void unlink() override;
    wlr_xdg_toplevel* toplevel() const override { return m_toplevel; }

    wlr_scene_tree* createTree(wlr_scene_tree* parent) override;
    void setTree(wlr_scene_tree* tree) override;
    void createMirror(wlr_scene_tree* parent) override;

    wlr_surface* surface() const override;
    const char* title() const override;
    const char* appId() const override;
    pid_t pid() const override;
    wlr_surface* parentSurface() const override;
    bool parentRequested() const override;
    void forEachSurface(SurfaceIterator iterator, void* data) const override;
    void forEachPopupSurface(SurfaceIterator iterator, void* data) const override;

    bool scheduledFullscreen() const override;
    bool currentFullscreen() const override;
    bool scheduledMaximized() const override;
    bool currentMaximized() const override;
    bool scheduledActivated() const override;
    bool requestedFullscreen() const override;
    bool requestedMaximized() const override;
    SurfaceSize scheduledSize() const override;
    SurfaceSize currentSize() const override;
    wlr_box geometry() const override;
    SizeHints sizeHints() const override;
    bool looksTiled() const override;

    void setWindowedFullscreen(bool windowed) override;
    void setFullscreen(bool fullscreen) override;
    void setMaximized(bool maximized) override;
    void setActivated(bool activated) override;
    void setTiled(std::uint32_t edges) override;
    void offerMinimize(bool offered) override;
    void setSuspended(bool suspended) override;
    bool suspended() const override;
    void close() override;
    [[nodiscard]] std::expected<void, std::string> kill() override;

    void windowUnmapped() override;

    bool initialized() const override;
    bool openingConfigurePending() const override;
    std::uint32_t configureSize(int width, int height) override;
    void adoptScheduledSize(int width, int height) override;
    void reassert() override;
    bool configureOutstanding() const override;
    std::optional<std::uint32_t> outstandingSerial() const override;
    bool configureAcknowledged() const override;
    bool configureSettled(std::uint32_t serial) const override;
    std::uint32_t committedSerial() const override;

  private:
    bool leavingWindowedFullscreen() const;
    static void onConfigure(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);
    static void onRequestMove(wl_listener* listener, void* data);
    static void onRequestResize(wl_listener* listener, void* data);
    static void onRequestMaximize(wl_listener* listener, void* data);
    static void onRequestMinimize(wl_listener* listener, void* data);
    static void onRequestFullscreen(wl_listener* listener, void* data);
    static void onSetParent(wl_listener* listener, void* data);
    static void onSetTitle(wl_listener* listener, void* data);
    static void onSetAppId(wl_listener* listener, void* data);

    ClientFrames& m_frames;
    const ViewGrabHooks& m_grab;
    wlr_xdg_toplevel* m_toplevel;
    // Masks older fullscreen configures until the client commits the windowed-fullscreen exit configure.
    std::optional<std::uint32_t> m_windowedExitSerial;
    wl_listener m_configure{};
    wl_listener m_destroy{};
    wl_listener m_requestMove{};
    wl_listener m_requestResize{};
    wl_listener m_requestMaximize{};
    wl_listener m_requestMinimize{};
    wl_listener m_requestFullscreen{};
    wl_listener m_setParent{};
    wl_listener m_setTitle{};
    wl_listener m_setAppId{};
  };

} // namespace umbriel
