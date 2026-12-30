#ifndef TYPES_SCENE_RENDER_CONTENT_H
#define TYPES_SCENE_RENDER_CONTENT_H

#include "types/scene/render.h"
#include "umbrielfx/render/pass.h"

// Draws a rect with its corners and clip, or the light of a border effect that the rect marks.
void render_rect_entry(
    const struct render_list_entry* entry, const struct render_data* data, const struct wlr_box* dst_box,
    const pixman_region32_t* render_region
);

// How a scene buffer draws on this pass: sampling, corners and color. `options` points into this struct, so it must
// not be copied.
struct scene_buffer_draw {
  struct fx_render_texture_options options;
  struct wlr_box corner_box;
  struct wlr_color_primaries primaries;
  float luminance_multiplier;
};

// Fills everything but the options' texture, clip and blend mode. `node_box` is the node's transformed box.
void scene_buffer_draw_init(
    struct scene_buffer_draw* draw, const struct render_list_entry* entry, const struct render_data* data,
    const struct wlr_box* node_box
);

#endif
