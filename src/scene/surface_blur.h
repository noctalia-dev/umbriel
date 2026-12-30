#pragma once

#include <optional>
#include <pixman.h>
#include <string>

extern "C" {
#include <umbrielfx/types/fx/clipped_region.h>
#include <wlr/util/box.h>
}

struct fx_effect_shader;
struct wlr_scene_buffer;
struct wlr_scene_blur;
struct wlr_scene_tree;
struct wlr_surface;

namespace umbriel {

  struct SurfaceBlurOptions {
    float ignoreAlpha = 0.0F;
    std::optional<bool> enabled;
    std::optional<bool> optimized;
    std::optional<bool> clientRequests = std::nullopt;
    std::string backdropEffect;
    // Translucent SSD band above the client, using the same blur/backdrop pass.
    // Owners opt in after checking eligibility and title-bar alpha. Popups leave zero.
    int frameTop = 0;
    // Glass styling only; combining ordinary native blur must not add a hairline.
    bool frameSeparator = false;
  };

  // True when the surface's opaque region does not cover surfaceBox, given in surface-local coordinates.
  bool surfaceTransparent(wlr_surface* surface, const wlr_box& surfaceBox);

  // A client's ext_background_effect_v1 request. The region is committed state in surface-local coordinates;
  // `source` is the surface-local box the blur node shows. It is not always the committed geometry: a fullscreen
  // buffer is centred and a cropped tiled window is clipped 1:1, so the owner names the box that maps onto the node.
  struct ClientBlurRegion {
    const pixman_region32_t* region = nullptr;
    wlr_box source{};
  };

  class EffectRegistry;

  // Owns the desired-state logic for one SceneFX backdrop-blur node. The node itself is a child of the owner's scene
  // tree and is freed by scene-tree teardown, never by this class (no destructor).
  class SurfaceBlur {
  public:
    // `effects` supplies the backdrop programs; null suits only an owner that never sets
    // SurfaceBlurOptions::backdropEffect.
    explicit SurfaceBlur(EffectRegistry* effects) : m_effects(effects) {}
    struct Target {
      wlr_box node{};    // content box in the parent's coordinates: the node's position and size
      wlr_box surface{}; // the same box in surface-local coordinates, for the opaque-region test
      fx_corner_radii corners{};
      // Opacity applied to the surface buffers, used only to decide whether an opaque client reveals the blur.
      float surfaceOpacity = 1.0F;
      // Overrides the surface's regular scene buffer as the transparency mask.
      wlr_scene_buffer* mask = nullptr;
      // A non-null region enables the blur on its own and clips it; the node box stays the whole surface so the mask
      // keeps its alignment.
      ClientBlurRegion client{};
    };
    // Creates/updates/disables the node under `parent` to match config and surface state.
    void
    update(wlr_scene_tree* parent, wlr_surface* surface, const Target& target, const SurfaceBlurOptions& options = {});
    // Opacity of the blur effect itself. Keep this independent from surface
    // opacity so compositor opacity matches equivalent client alpha.
    void setAlpha(float alpha);
    // Forces a live blur of everything below, overriding the optimized option, for a surface drawn over scene
    // content the cached background blur lacks.
    void setLive(bool live);
    // Disable the node (unmap path); update() re-enables.
    void hide();
    wlr_scene_blur* node() const { return m_node; }
    bool hasBackdrop() const { return m_backdrop != nullptr; }

  private:
    EffectRegistry* m_effects;
    wlr_scene_blur* m_node = nullptr;
    fx_effect_shader* m_backdrop = nullptr;
    bool m_optimized = false;
    bool m_live = false;
    float m_alpha = 1.0F;
  };

} // namespace umbriel
