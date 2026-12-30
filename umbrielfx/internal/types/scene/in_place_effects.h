#ifndef TYPES_SCENE_IN_PLACE_EFFECTS_H
#define TYPES_SCENE_IN_PLACE_EFFECTS_H

#include "types/scene/render.h"

struct animated_subtree;

// Runs the node's in-place slots over what its subtree has drawn into the
// current target, within its corner box when it has one. `box` and
// `logical_box` are the node's boxes in that target. Nothing runs when `clip`
// misses the rectangle, so feedback history carries over.
void render_in_place_slots(
    const struct animated_subtree* subtree, const struct render_data* data, const struct wlr_box* box,
    const struct wlr_box* logical_box, const pixman_region32_t* clip
);

#endif
