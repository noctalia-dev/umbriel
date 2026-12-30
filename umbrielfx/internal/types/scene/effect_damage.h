#ifndef TYPES_SCENE_EFFECT_DAMAGE_H
#define TYPES_SCENE_EFFECT_DAMAGE_H

#include "types/scene/render.h"

struct scene_effects;
struct scene_output_effects;

// Adds `box` (buffer coordinates) to the output's damage without scheduling a
// frame: this runs inside build_state, where a schedule would loop.
void scene_output_damage_box_quiet(struct wlr_scene_output* scene_output, const struct wlr_box* box);
bool region_touches_box(const pixman_region32_t* region, const struct wlr_box* box);
// The drawn box of an effect in buffer coordinates: node bounds plus expand.
bool animation_effect_box(struct scene_animation* animation, const struct render_data* data, struct wlr_box* box);

// Grows `damage` to cover every persistent effect box and output effect box
// it touches, and repeats until nothing grows: covering one box can reach
// another. A program may read any texel of its box, and its input only holds
// this frame's pixels where they were damaged. With `commit` the growth also
// reaches the damage ring and the commit damage.
bool expand_damage_to_effects(
    struct wlr_scene_output* scene_output, struct scene_effects* effects,
    const struct scene_output_effects* output_effects, const struct render_data* data, pixman_region32_t* damage,
    bool commit
);

#endif
