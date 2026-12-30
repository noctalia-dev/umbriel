#ifndef UMBRIELFX_TYPES_SCENE_SHADOW_H
#define UMBRIELFX_TYPES_SCENE_SHADOW_H

#include "umbrielfx/types/fx/clipped_region.h"
#include "umbrielfx/types/wlr_scene.h"

/** A scene-graph node displaying a shadow */
struct wlr_scene_shadow {
  struct wlr_scene_node node;
  int width, height;
  int corner_radius;
  float color[4];
  float blur_sigma;

  struct clipped_region clipped_region;
  // Expand the rounded content box after output pixel alignment.
  int clip_outset;
};

/**
 * If this node represents a wlr_scene_shadow, that shadow will be returned. It
 * is not legal to feed a node that does not represent a wlr_scene_shadow.
 */
struct wlr_scene_shadow* wlr_scene_shadow_from_node(struct wlr_scene_node* node);

/**
 * Add a node displaying a shadow to the scene-graph.
 */
struct wlr_scene_shadow* wlr_scene_shadow_create(
    struct wlr_scene_tree* parent, int width, int height, int corner_radius, float blur_sigma, const float color[4]
);

/**
 * Change the width and height of an existing shadow node.
 */
void wlr_scene_shadow_set_size(struct wlr_scene_shadow* shadow, int width, int height);

/**
 * Change the corner radius of an existing shadow node.
 */
void wlr_scene_shadow_set_corner_radius(struct wlr_scene_shadow* shadow, int corner_radius);

/**
 * Change the blur_sigma of an existing shadow node.
 */
void wlr_scene_shadow_set_blur_sigma(struct wlr_scene_shadow* shadow, float blur_sigma);

/**
 * Change the color of an existing shadow node.
 */
void wlr_scene_shadow_set_color(struct wlr_scene_shadow* shadow, const float color[4]);

/**
 * Sets the region where to clip the shadow.
 *
 * For there to be corner rounding of the clipped region, the corner radius and
 * corners must be non-zero.
 *
 * NOTE: The positioning is node-relative.
 */
void wlr_scene_shadow_set_clipped_region(struct wlr_scene_shadow* shadow, struct clipped_region clipped_region);

void wlr_scene_shadow_set_clip_outset(struct wlr_scene_shadow* shadow, int outset);

#endif
