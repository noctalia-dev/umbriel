#pragma once
#include "scene/surface_blur.h"

#include <list>
#include <vector>
#include <wayland-server-core.h>

struct wlr_xdg_popup;
struct wlr_xdg_popup_configure;
struct wlr_scene_tree;

namespace umbriel {

  class BackgroundEffectManager;
  class EffectRegistry;
  class ShellMaterial;

  // What a popup draws its backdrop with.
  struct PopupServices {
    EffectRegistry& effects;
    BackgroundEffectManager& backgroundEffects;
    ShellMaterial& shellMaterial;
  };

  class Popup {
  public:
    Popup(wlr_xdg_popup* popup, wlr_scene_tree* parentTree, wlr_scene_tree* captureTree, const PopupServices& services);
    ~Popup();

    Popup(const Popup&) = delete;
    Popup& operator=(const Popup&) = delete;

    // Re-reads the blur configuration for every live popup; a popup commits no frame while a menu sits open, so a
    // reload would otherwise leave its blur on screen.
    static void refreshAllBlur();
    // The popup whose commit listener is on `surface`, or nullptr.
    static Popup* fromSurface(wlr_surface* surface);

    wlr_scene_blur* blurNode() const { return m_blur.node(); }
    // Drops the blur node without touching it, for a parent whose scene is already gone.
    void forgetBlur();
    void updateBlur();

  private:
    static std::vector<Popup*>& livePopups();

    static void onCommit(wl_listener* listener, void* data);
    static void onReposition(wl_listener* listener, void* data);
    static void onConfigure(wl_listener* listener, void* data);
    static void onMap(wl_listener* listener, void* data);
    static void onUnmap(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);

    void handleCommit();
    void syncBackdrop();
    void handleReposition();
    void handleConfigure();
    void unconstrain();
    void handleMap();
    void handleDestroy();

    wlr_xdg_popup* m_popup = nullptr;
    PopupServices m_services;
    SurfaceBlur m_blur;
    std::list<wlr_xdg_popup_configure> m_repositions;

    wl_listener m_commit{};
    wl_listener m_reposition{};
    wl_listener m_configure{};
    wl_listener m_map{};
    wl_listener m_unmap{};
    wl_listener m_destroy{};
  };

} // namespace umbriel
