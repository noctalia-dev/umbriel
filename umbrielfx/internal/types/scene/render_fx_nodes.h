#ifndef TYPES_SCENE_RENDER_FX_NODES_H
#define TYPES_SCENE_RENDER_FX_NODES_H

#include "types/fx/clipped_region.h"
#include "types/scene/render.h"

struct fx_gles_render_pass;

// Adds to `pass` the output pixels that a buffer at (x, y) in the layout fills with alpha at or above `ignore_alpha`
// for certain when it is drawn into a blur's transparency mask. `tex` is the buffer's texture.
void scene_buffer_mask_pass_region(
    struct wlr_scene_buffer* buffer, struct wlr_texture* tex, const struct render_data* data, int x, int y,
    float ignore_alpha, pixman_region32_t* pass
);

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

// Narrows `region`, in buffer coordinates, to the pixels the clip region of a blur node at (x, y) from the output lets
// it draw. Damage planning uses it too, so the plan covers exactly the drawn pixels.
void scene_blur_clip_to_drawn(
    struct wlr_scene_node* node, const struct render_data* data, int x, int y, pixman_region32_t* region
);

void render_blur_entry(
    struct wlr_scene_node* node, const struct render_data* data, struct fx_gles_render_pass* fx_pass,
    struct wlr_scene* scene, pixman_region32_t* render_region, struct wlr_box dst_box, int x, int y,
    enum wl_output_transform node_transform
);

#endif
