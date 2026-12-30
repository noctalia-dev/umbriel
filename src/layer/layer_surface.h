#pragma once

#include "config/config.h"
#include "config/rules.h"
#include "core/animatable.h"
#include "core/animated_value.h"
#include "core/session_context.h"
#include "scene/glass_shape.h"
#include "scene/node.h"
#include "scene/scene_context.h"
#include "scene/surface_blur.h"

#include <wayland-server-core.h>

struct wlr_layer_surface_v1;
struct wlr_scene_layer_surface_v1;
struct wlr_scene_tree;
struct wlr_surface;
struct wlr_xdg_popup;

namespace umbriel {

  class BackgroundEffectManager;
  class DesktopOutput;
  class LayerSurfaces;
  class ShellMaterial;

  class LayerSurface : public SceneNode, public Animatable {
  public:
    // Resolve a layer owner through subsurfaces and nested XDG popups.
    static LayerSurface* fromSurface(wlr_surface* surface);

    // Leaves layerSurface() null when the surface has nowhere to appear, and tells the client.
    LayerSurface(
        LayerSurfaces& owner, wlr_layer_surface_v1* layerSurface, SceneContext context, SessionContext session,
        ShellMaterial& material, BackgroundEffectManager& backgroundEffects
    );
    ~LayerSurface() override;

    LayerSurface(const LayerSurface&) = delete;
    LayerSurface& operator=(const LayerSurface&) = delete;

    wlr_layer_surface_v1* layerSurface() const { return m_layerSurface; }
    wlr_scene_layer_surface_v1* scene() const { return m_scene; }
    bool mapped() const { return m_mapped; }
    bool captureBlocked() const { return m_rule.blockCapture.value_or(false); }
    bool exclusiveKeyboard() const;
    bool acceptsKeyboard() const;
    bool hasKeyboardFocus() const;
    bool coversBackground(const wlr_box& box) const;
    SurfaceBlurOptions blurOptions() const;
    SurfaceBlurOptions popupBlurOptions() const;

    void focus();
    // A grabbing xdg_popup of this layer mapped. wlroots routes the grab's keys to the seat's focused surface and
    // never moves focus itself, so an on-demand layer that does not hold the keyboard yet takes it here.
    void focusForPopupGrab();
    void unconstrainPopup(wlr_xdg_popup* popup);
    // Push the owning output's scale to every surface of this layer surface
    // (fractional-scale + preferred buffer scale, popups included).
    void notifyOutputScale();
    void updateDimBehind();
    void syncBackdrop(bool refreshShape);
    DesktopOutput* output() const;

    AnimationPhase animationPhase() const override { return AnimationPhase::Overlays; }
    bool tickAnimations(double nowMsec) override;
    bool hasActiveAnimations() const override { return m_fade.animating(); }
    bool animatesOn(const DesktopOutput* output) const override;
    void applyConfig();
    void refreshStartupRuleEffects();

  private:
    static void onMap(wl_listener* listener, void* data);
    static void onUnmap(wl_listener* listener, void* data);
    static void onCommit(wl_listener* listener, void* data);
    static void onDestroy(wl_listener* listener, void* data);
    static void onNewPopup(wl_listener* listener, void* data);
    static void onSceneUpdate(wl_listener* listener, void* data);
    static void onSceneDestroy(wl_listener* listener, void* data);

    void handleMap();
    void handleUnmap();
    void handleCommit();
    void handleDestroy();
    void handleNewPopup(void* data);
    void reparentToLayer(uint32_t layer);
    void syncPopupTree();
    void notifyDesktopStack();
    void resolveRule(uint32_t layer);
    void updateBlur();
    void stopBackdropClock();
    void updateCaptureProtection();
    void applyFadeAlpha();
    void beginCloseAnimation(wlr_scene_tree* tree);

    LayerSurfaces& m_owner;
    SceneContext m_context;
    SessionContext m_session;
    ShellMaterial& m_material;
    BackgroundEffectManager& m_backgroundEffects;
    wlr_layer_surface_v1* m_layerSurface = nullptr;
    wlr_scene_layer_surface_v1* m_scene = nullptr;
    wlr_scene_tree* m_popupTree = nullptr;
    SurfaceBlur m_blur;
    std::vector<GlassBody> m_bodies;
    bool m_backdropTimed = false;
    ResolvedLayerRule m_rule;
    AnimatedValue m_fade{1.0};
    bool m_mapped = false;

    wl_listener m_map{};
    wl_listener m_unmap{};
    wl_listener m_commit{};
    wl_listener m_destroy{};
    wl_listener m_newPopup{};
    wl_listener m_sceneUpdate{};
    wl_listener m_sceneDestroy{};
  };

} // namespace umbriel
