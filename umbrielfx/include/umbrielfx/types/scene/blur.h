#ifndef UMBRIELFX_TYPES_SCENE_BLUR_H
#define UMBRIELFX_TYPES_SCENE_BLUR_H

#include "umbrielfx/types/fx/clipped_region.h"
#include "umbrielfx/types/linked_node.h"
#include "umbrielfx/types/wlr_scene.h"

#include <pixman.h>

struct fx_shell_tile {
  struct wlr_box box;          // Physical pixels in output orientation.
  struct wlr_texture* texture; // RGB: coverage, stroke, shadow.
};

// Logical coordinates relative to the node. Colors are straight RGBA.
struct fx_shell_material {
  int edge; // top, bottom, left, right
  float x, y, width, height, radius, frame;
  float panel_start, panel_end, depth, panel_radius;
  float tint[4], border[4], border_width;
  float shadow_color[3], shadow_alpha, shadow_x, shadow_y, shadow_softness;
  bool blur;
  bool detached;
  float reveal;     // Signed distance from the named body edge, including shadow.
  float corners[4]; // TL, TR, BR, BL. Negative radii flare beyond the bar.
  // Replaces analytic geometry. Array and textures are borrowed until the next setter or node destruction.
  const struct fx_shell_tile* tiles;
  size_t tile_count;
};

struct wlr_scene_blur {
  struct wlr_scene_node node;
  int width, height;

  struct fx_corner_radii corners;
  struct clipped_region clipped_region;

  float strength;
  float alpha;
  float ignore_alpha;

  bool should_only_blur_bottom_layer;

  struct linked_node transparency_mask_source;
  bool has_shell_material;
  struct fx_shell_material shell;
  // Node-local region that contributes independently of the client alpha mask.
  // Used for a compositor-owned title bar in a shared window backdrop.
  struct wlr_box unmasked_box;
};

/** A scene-graph node telling SceneFX to render the optimized blur */
struct wlr_scene_optimized_blur {
  struct wlr_scene_node node;
  int width, height;

  bool dirty;
};

// Sets the global blur parameters
void wlr_scene_set_blur_data(
    struct wlr_scene* scene, int num_passes, int radius, float noise, float brightness, float contrast, float saturation
);

// Sets the global blur num_passes parameter
void wlr_scene_set_blur_num_passes(struct wlr_scene* scene, int num_passes);

// Sets the global blur radius parameter
void wlr_scene_set_blur_radius(struct wlr_scene* scene, int radius);

// Sets the global blur noise parameter
void wlr_scene_set_blur_noise(struct wlr_scene* scene, float noise);

// Sets the global blur brightness parameter
void wlr_scene_set_blur_brightness(struct wlr_scene* scene, float brightness);

// Sets the global blur contrast parameter
void wlr_scene_set_blur_contrast(struct wlr_scene* scene, float contrast);

// Sets the global blur saturation parameter
void wlr_scene_set_blur_saturation(struct wlr_scene* scene, float saturation);

struct wlr_scene_blur* wlr_scene_blur_from_node(struct wlr_scene_node* node);

/**
 * Add a node displaying a blur to the scene-graph.
 */
struct wlr_scene_blur* wlr_scene_blur_create(struct wlr_scene_tree* parent, int width, int height);

// The caller damages old and new ink, including the offset silhouette expanded by shadow_softness plus AA.
void wlr_scene_blur_set_shell_material(struct wlr_scene_blur* blur, const struct fx_shell_material* material);

/**
 * Change the width and height of an existing blur node.
 */
void wlr_scene_blur_set_size(struct wlr_scene_blur* blur, int width, int height);

/** Set a client-declared surface-local blur region; NULL restores rule-based masking. */
bool wlr_scene_blur_set_region(
    struct wlr_scene_blur* blur, const pixman_region32_t* requested, const struct wlr_box* source
);

/** The stored surface-local request clipped to its source, or NULL for rule-based blur. */
const pixman_region32_t* wlr_scene_blur_get_region(const struct wlr_scene_blur* blur);

/**
 * Change the corner radius of all corners of an existing blur node.
 */
void wlr_scene_blur_set_corner_radius(struct wlr_scene_blur* blur, int corner_radius);

/**
 * Change the corners of an existing blur node.
 */
void wlr_scene_blur_set_corner_radii(struct wlr_scene_blur* blur, struct fx_corner_radii);

/**
 * Make the blur node only blur the bottom layer of the scene
 */
void wlr_scene_blur_set_should_only_blur_bottom_layer(struct wlr_scene_blur* blur, bool should_only_blur_bottom_layer);

/**
 * Set the transparency mask source for the blur, only rendering blur where the
 * Mask source is actually rendering (e.g. skip transparent spaces)
 */
void wlr_scene_blur_set_transparency_mask_source(struct wlr_scene_blur* blur, struct wlr_scene_buffer* source);

/**
 * get the transparency mask source for the blur
 */
struct wlr_scene_buffer* wlr_scene_blur_get_transparency_mask_source(struct wlr_scene_blur* blur);

/**
 * Sets the blur alpha from 1.0f -> 0.0f. This adjusts the actual alpha of the blur.
 * Default is 1.0f.
 *
 * Lower values without also adjusting the strength will look off.
 *
 * Can be used combined with strength to create a good-looking
 * fade-out effect.
 */
void wlr_scene_blur_set_alpha(struct wlr_scene_blur* blur, float alpha);

/**
 * Sets the blur strength from 1.0f -> 0.0f. This adjusts how strong the blur is
 * relative to the base 1.0 value.
 *
 * Can be used combined with alpha to create a good-looking
 * fade-out effect.
 */
void wlr_scene_blur_set_strength(struct wlr_scene_blur* blur, float strength);

/**
 * Skip blurring pixels whose transparency-mask alpha is below this threshold
 * (0.0..1.0). 0.0 blurs the whole node box. Only effective when a
 * transparency mask source is set. Default 0.0.
 */
void wlr_scene_blur_set_ignore_alpha(struct wlr_scene_blur* blur, float ignore_alpha);
void wlr_scene_blur_set_unmasked_box(struct wlr_scene_blur* blur, const struct wlr_box* box);

/**
 * Sets the region where to clip the blur.
 *
 * For there to be corner rounding of the clipped region, the corner radius and
 * corners must be non-zero.
 *
 * NOTE: The positioning is node-relative.
 */
void wlr_scene_blur_set_clipped_region(struct wlr_scene_blur* blur, struct clipped_region clipped_region);

/**
 * If this node represents a wlr_scene_optimized_blur node, that node will
 * be returned. It is not legal to feed a node that does not represent
 * a wlr_scene_optimized_blur.
 */
struct wlr_scene_optimized_blur* wlr_scene_optimized_blur_from_node(struct wlr_scene_node* node);

/**
 * Add a node indicating to the renderer to render optimized blur to the scene-graph.
 * NOTE: Has to be positioned where to draw the optimized blur. This allows
 * for unique effects like only blurring half of the output.
 */
struct wlr_scene_optimized_blur* wlr_scene_optimized_blur_create(struct wlr_scene_tree* parent, int width, int height);

/**
 * Change the width and height of an existing blur node.
 * This calls `wlr_scene_optimized_blur_mark_dirty` as well
 */
void wlr_scene_optimized_blur_set_size(struct wlr_scene_optimized_blur* blur_node, int width, int height);

/**
 * Tells the renderer to re-render the optimized blur.
 * This is very expensive so should only be called when needed.
 *
 * An example use would be to call this when a "static" node changes, like a
 * wallpaper.
 */
void wlr_scene_optimized_blur_mark_dirty(struct wlr_scene_optimized_blur* blur_node);

#endif
