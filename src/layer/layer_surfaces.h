#pragma once

#include "core/session_context.h"
#include "scene/scene_context.h"

#include <functional>
#include <memory>
#include <span>
#include <vector>
#include <wayland-server-core.h>

struct wlr_layer_surface_v1;
struct wlr_scene_tree;
struct wlr_surface;
struct wlr_xdg_popup;

namespace umbriel {

  class BackgroundEffectManager;
  class DesktopOutput;
  class LayerSurface;
  class ShellMaterial;

  // Serves the layer shell and owns every layer surface, in the order they appeared.
  class LayerSurfaces {
  public:
    // What a layer surface reports to the desktop around it.
    struct Hooks {
      // A layer surface is about to take the keyboard. It returns to `from` afterwards, unless that is null.
      std::function<void(wlr_surface* from)> takesKeyboard;
      // A layer surface can no longer hold the keyboard it has, or had when it unmapped.
      std::function<void()> keyboardReleased;
      // Which surfaces the user can see changed.
      std::function<void()> visibilityChanged;
      // The surfaces below the windows changed on this output.
      std::function<void(DesktopOutput* output)> desktopStackChanged;
      // A popup of a layer surface, to be shown under `parent`.
      std::function<void(wlr_xdg_popup* popup, wlr_scene_tree* parent)> popupOpened;
    };

    LayerSurfaces(
        SceneContext scene, SessionContext session, ShellMaterial& material, BackgroundEffectManager& backgroundEffects,
        Hooks hooks
    );
    ~LayerSurfaces();

    LayerSurfaces(const LayerSurfaces&) = delete;
    LayerSurfaces& operator=(const LayerSurfaces&) = delete;

    void connect(wl_display* display);
    void disconnect();

    const Hooks& hooks() const { return m_hooks; }
    std::span<const std::unique_ptr<LayerSurface>> all() const { return m_surfaces; }
    // The client destroyed the surface: forgets it and has `output` arranged without it.
    void remove(const LayerSurface& surface, DesktopOutput* output);
    void clear();

    // The surface holding exclusive keyboard focus, if any. While one exists it owns the seat and views only get
    // chrome, not the keyboard.
    LayerSurface* exclusiveKeyboard() const;

  private:
    static void onNewSurface(wl_listener* listener, void* data);

    SceneContext m_scene;
    SessionContext m_session;
    ShellMaterial& m_material;
    BackgroundEffectManager& m_backgroundEffects;
    Hooks m_hooks;
    std::vector<std::unique_ptr<LayerSurface>> m_surfaces;
    wl_listener m_newSurface{};
  };

} // namespace umbriel
