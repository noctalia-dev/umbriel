#ifndef TYPES_SCENE_RENDER_FX_NODES_H
#define TYPES_SCENE_RENDER_FX_NODES_H

#include "types/fx/clipped_region.h"
#include "types/scene/render.h"

struct fx_gles_render_pass;

void render_border_entry(
    struct wlr_scene_node* node, const struct render_data* data, struct fx_gles_render_pass* fx_pass,
    pixman_region32_t* render_region, struct wlr_box dst_box, int x, int y, enum wl_output_transform node_transform
);

// The shape a shadow at (x, y) from the output is cut out by, in buffer pixels, before its clip_outset grows it.
struct clipped_fregion shadow_clip_shape(
    struct wlr_scene_shadow* shadow, const struct render_data* data, int x, int y,
    enum wl_output_transform node_transform
);

void render_shadow_entry(
    struct wlr_scene_node* node, const struct render_data* data, struct fx_gles_render_pass* fx_pass,
    pixman_region32_t* render_region, struct wlr_box dst_box, int x, int y, enum wl_output_transform node_transform
);

void render_optimized_blur_entry(
    struct wlr_scene_node* node, const struct render_data* data, struct fx_gles_render_pass* fx_pass,
    struct wlr_scene* scene, struct wlr_box dst_box
);

void render_blur_entry(
    struct wlr_scene_node* node, const struct render_data* data, struct fx_gles_render_pass* fx_pass,
    struct wlr_scene* scene, pixman_region32_t* render_region, struct wlr_box dst_box, int x, int y,
    enum wl_output_transform node_transform
);

#endif
