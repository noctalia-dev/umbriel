#ifndef UMBRIELFX_TYPES_SCENE_BORDER_H
#define UMBRIELFX_TYPES_SCENE_BORDER_H

#include "umbrielfx/types/fx/clipped_region.h"
#include "umbrielfx/types/wlr_scene.h"

/** A scene-graph node displaying a two-color rounded border in one pass */
struct wlr_scene_border {
  struct wlr_scene_node node;
  int width, height;
  float inner_width, outer_width;
  float inner_color[4];
  float outer_color[4];
  struct clipped_region clipped_region;
  struct fx_corner_radii seam_corners;
  struct fx_corner_radii outer_corners;
  bool continuous_sampling;
};

/**
 * If this node represents a wlr_scene_border, that border will be returned. It
 * is not legal to feed a node that does not represent a wlr_scene_border.
 */
struct wlr_scene_border* wlr_scene_border_from_node(struct wlr_scene_node* node);

/**
 * Add a node displaying a two-color rounded border.
 *
 * Colors must be premultiplied. Widths are logical pixels. Geometry is set
 * separately so callers can update every shape field atomically.
 */
struct wlr_scene_border*
wlr_scene_border_create(struct wlr_scene_tree* parent, const float inner_color[4], const float outer_color[4]);

/**
 * The clipped region is the transparent content box and its inner corner radii.
 * Seam and outer radii describe the other two nested contours explicitly.
 */
void wlr_scene_border_set_geometry(
    struct wlr_scene_border* border, int width, int height, float inner_width, float outer_width,
    struct clipped_region clipped_region, struct fx_corner_radii seam_corners, struct fx_corner_radii outer_corners
);

void wlr_scene_border_set_colors(
    struct wlr_scene_border* border, const float inner_color[4], const float outer_color[4]
);

/** Preserve continuous sub-pixel border geometry and coverage while presentation bounds animate. */
void wlr_scene_border_set_continuous_sampling(struct wlr_scene_border* border, bool enabled);

#endif
