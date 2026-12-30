#ifndef TYPES_SCENE_RENDER_FX_NODES_H
#define TYPES_SCENE_RENDER_FX_NODES_H

#include "types/fx/clipped_region.h"
#include "types/scene/render.h"

struct wlr_scene_shadow;
struct fx_gles_render_pass;

// Adds to `pass` the output pixels that a buffer at (x, y) in the layout fills with alpha at or above `ignore_alpha`
// for certain when it is drawn into a blur's transparency mask. `tex` is the buffer's texture.
void scene_buffer_mask_pass_region(
    struct wlr_scene_buffer* buffer, struct wlr_texture* tex, const struct render_data* data, int x, int y,
    float ignore_alpha, pixman_region32_t* pass
);

// The shape a shadow at (x, y) from the output is cut out by, in buffer pixels, before its clip_outset grows it.
struct clipped_fregion shadow_clip_shape(struct wlr_scene_shadow* shadow, const struct render_data* data, int x, int y);

// Narrows `region`, in buffer coordinates, to the pixels the clip region of a blur node at (x, y) from the output lets
// it draw. Damage planning uses it too, so the plan covers exactly the drawn pixels.
void scene_blur_clip_to_drawn(
    struct wlr_scene_node* node, const struct render_data* data, int x, int y, pixman_region32_t* region
);

// Each draws one entry over `node_box`, its transformed box, within `render_region`. A blur narrows the region to
// what its own shape covers.
void render_border_entry(
    const struct render_list_entry* entry, const struct render_data* data, const struct wlr_box* node_box,
    pixman_region32_t* render_region
);
void render_shadow_entry(
    const struct render_list_entry* entry, const struct render_data* data, const struct wlr_box* node_box,
    pixman_region32_t* render_region
);
void render_blur_entry(
    const struct render_list_entry* entry, const struct render_data* data, const struct wlr_box* node_box,
    pixman_region32_t* render_region
);
// Renders the output's optimized blur when the node is dirty and something in the frame samples it.
void render_optimized_blur_entry(
    const struct render_list_entry* entry, const struct render_data* data, const struct wlr_box* dst_box
);

#endif
