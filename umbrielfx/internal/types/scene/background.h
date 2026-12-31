#ifndef TYPES_SCENE_BACKGROUND_H
#define TYPES_SCENE_BACKGROUND_H

#include "umbrielfx/types/wlr_scene.h"

#include <pixman.h>

// Fills `clip` of the buffer with the scene's background color.
void render_background(
    struct wlr_render_pass* render_pass, const struct wlr_scene* scene, const struct wlr_buffer* buffer,
    const pixman_region32_t* clip, enum wlr_render_blend_mode blend_mode
);
// Whether a rect or single-pixel buffer paints exactly what the background clear does, so that it renders nothing
// the clear would not.
bool scene_node_matches_background(struct wlr_scene_node* node, const float background[static 4]);

#endif
