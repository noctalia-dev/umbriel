#ifndef UMBRIELFX_TYPES_SCENE_SURFACE_H
#define UMBRIELFX_TYPES_SCENE_SURFACE_H

#include "umbrielfx/types/wlr_scene.h"

#include <wlr/render/color.h>

/**
 * Set a compositor opacity multiplier in [0, 1] for scene surfaces under node.
 * The closest multiplier on the node or its ancestors takes precedence. An
 * explicit 1 overrides outer multipliers. It is combined with committed client
 * alpha before updating each scene surface's buffer.
 *
 * Changed multipliers refresh existing surfaces, including disabled nodes.
 * New surfaces inherit the multiplier when created. Plain scene buffers are
 * unaffected. The multiplier is stored in a node addon, independently of other
 * scenes displaying the same wlr_surface. Returns false on allocation failure.
 */
bool wlr_scene_node_set_surface_opacity(struct wlr_scene_node* node, float opacity);

struct wlr_scene_surface_color_state {
  // Zero leaves the transfer function unspecified and follows output SDR policy.
  enum wlr_color_transfer_function transfer_function;
  enum wlr_color_named_primaries primaries;
  float luminance_multiplier;
  const struct wlr_color_primaries* custom_primaries;
  struct wlr_color_luminances luminances;
  bool absolute_luminance;
  // Decode for a curve the named field cannot express: an EOTF exponent
  // (0 = none) or a 3x1D LUT transform (NULL = none). Both are exact, so a
  // description that carries one renders without substitution.
  float transfer_function_power;
  struct wlr_color_transform* decode_transform;
};

typedef void (*wlr_scene_surface_color_resolver_func_t)(
    struct wlr_surface* surface, struct wlr_scene_surface_color_state* state, void* data
);

/**
 * Resolve compositor-managed surface color before applying it to scene buffers.
 * The callback receives the surface's committed wlroots color state and may
 * replace it. It runs when a scene surface is created or reconfigured.
 *
 * Passing NULL removes the resolver. Existing surfaces can be refreshed with
 * wlr_scene_surface_update_color(). Returns false on allocation failure.
 */
bool wlr_scene_set_surface_color_resolver(
    struct wlr_scene* scene, wlr_scene_surface_color_resolver_func_t resolver, void* data
);

/**
 * Apply the surface's resolved committed color, damaging only changed state.
 * This also works for surfaces under disabled scene trees.
 */
void wlr_scene_surface_update_color(struct wlr_scene_surface* surface);

/**
 * Sets how many surface-local units make up one scene unit, for every surface
 * in the subsurface trees under this scene node. Such a surface is shown at
 * 1/scale of its surface size: Xwayland, for one, can draw at an output's
 * physical resolution. Clip boxes stay in scene units, and wlr_scene_node_at()
 * reports surface-local coordinates. The default is 1.
 */
void wlr_scene_subsurface_tree_set_scale(struct wlr_scene_node* node, double scale);

/**
 * Gets the size a scene surface is shown at, in scene units: its surface size
 * divided by its scale (see wlr_scene_subsurface_tree_set_scale()).
 */
void wlr_scene_surface_get_size(const struct wlr_scene_surface* surface, int* width, int* height);

/**
 * Gets the clip box of a scene surface, in scene units (see
 * wlr_scene_subsurface_tree_set_clip()). An empty box means the surface is not
 * clipped. A clipped surface's buffer is placed at the clip origin, so this is
 * the offset from the buffer's position back to the surface origin.
 */
void wlr_scene_surface_get_clip(const struct wlr_scene_surface* surface, struct wlr_box* clip);

#endif
