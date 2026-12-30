#ifndef TYPES_SCENE_CAPTURE_BOX_H
#define TYPES_SCENE_CAPTURE_BOX_H

#include "types/scene/render.h"

struct wlr_box box_union(struct wlr_box a, struct wlr_box b);
// The buffer box of layout `bounds` grown by `expand` logical pixels.
struct wlr_box region_to_buffer_box(const pixman_region32_t* bounds, int expand, const struct render_data* data);
// The box to capture so that `box` is covered where the target shows it, in sizes that repeat between frames.
struct wlr_box animation_capture_box(
    const struct render_data* data, struct scene_animation* animation, struct wlr_box box, bool shadow
);
// The whole box of a dragged subtree that reaches past the target, which its deformation still samples. False when
// the target covers it.
bool drag_offscreen_capture_box(
    struct scene_animation* animation, const struct render_data* data, const pixman_region32_t* bounds,
    struct wlr_box* capture_box
);
// `data` for drawing into a capture over `box`. The caller finishes its damage.
void init_capture_render_data(struct render_data* capture, const struct render_data* data, const struct wlr_box* box);

#endif
