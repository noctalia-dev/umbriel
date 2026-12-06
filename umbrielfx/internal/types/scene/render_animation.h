#ifndef TYPES_SCENE_RENDER_ANIMATION_H
#define TYPES_SCENE_RENDER_ANIMATION_H

#include "types/scene/render.h"

struct fx_gles_render_pass;
struct scene_output_effects;

struct wlr_box box_union(struct wlr_box a, struct wlr_box b);

bool blur_node_in_suboutput_capture(
    struct wlr_scene_node* node, const struct render_data* data, const struct fx_gles_render_pass* pass
);

void render_animated_range(
    struct render_list_entry* entries, int high, int low, struct wlr_scene_node* stop, const struct render_data* data
);

bool expand_damage_to_effects(
    struct wlr_scene_output* scene_output, struct scene_effects* effects,
    const struct scene_output_effects* output_effects, const struct render_data* data, pixman_region32_t* damage,
    bool commit
);

#endif
