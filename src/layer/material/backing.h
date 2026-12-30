#pragma once

#include "layer/material/material.h"

#include <memory>

namespace umbriel::shellMaterial {
  class Outline;
  class OutlineMask;
  class Region;

  // The output a backing is drawn on, with its logical size rounded up to cover every physical pixel.
  struct Canvas {
    wlr_scene_output* output;
    int width, height;
  };

  // The scene node a surface's material is drawn with, at the bottom of the surface's own tree. The node dies with that
  // tree. Each show call returns false when memory runs out, and leaves the backing hidden.
  class Backing {
  public:
    Backing();
    ~Backing();

    Backing(const Backing&) = delete;
    Backing& operator=(const Backing&) = delete;

    void hide();
    // Draws the body the material itself describes.
    [[nodiscard]] bool show(const Canvas& canvas, wlr_scene_tree* tree, Material material, float opacity);
    // Draws the part of a shared outline inside `clip`.
    [[nodiscard]] bool showOutline(
        const Canvas& canvas, wlr_scene_tree* tree, Material material, float opacity, const Outline& outline,
        const Region& clip
    );
    // Draws only the shadow around a popup's window geometry, whose origin is the origin of `tree`.
    [[nodiscard]] bool showPopupShadow(wlr_scene_tree* tree, Material material, const wlr_box& geometry);

  private:
    static void onNodeDestroy(wl_listener* listener, void* data);

    bool ensureNode(wlr_scene_tree* tree);
    bool place(wlr_scene_tree* tree, float opacity);
    bool publish(const Canvas& canvas, const Material& material, const Region& clip, const Region& damage);

    wlr_scene_blur* m_node = nullptr;
    std::unique_ptr<OutlineMask> m_mask;
    wl_listener m_nodeDestroy{};
  };

} // namespace umbriel::shellMaterial
