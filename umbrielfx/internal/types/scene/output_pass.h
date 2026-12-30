#ifndef TYPES_SCENE_OUTPUT_PASS_H
#define TYPES_SCENE_OUTPUT_PASS_H

#include "types/scene/render.h"

struct capture_composition;
struct fx_framebuffer;
struct fx_offscreen_buffers;
struct scene_blur_usage;

// Whether the output keeps idle scratch buffers this frame instead of retiring them by age.
bool scene_output_defers_scratch(
    const struct wlr_scene_output* scene_output, const struct wlr_scene_output_state_options* options
);
// Begins the frame's render pass on `buffer`, composing in a target that blur can sample when `usage` needs one, which
// it records there. NULL when the pass cannot begin.
struct wlr_render_pass* scene_output_begin_pass(
    const struct render_data* data, struct wlr_buffer* buffer, const struct wlr_buffer_pass_options* pass_options,
    const struct capture_composition* capture, struct scene_blur_usage* usage
);
// Applies the frame's options to the pass, grows its damage for blur and attaches the output's effect buffers.
// Returns the buffer holding the pixels blur will spoil around the damage, to draw back after the scene, or NULL.
// `rebuild_box` is the layout box of a revived optimized blur, or NULL.
struct fx_framebuffer* scene_output_prepare_pass(
    struct render_data* data, struct wlr_output_state* state, const struct wlr_scene_output_state_options* options,
    const struct scene_blur_usage* usage, struct fx_offscreen_buffers* fbos, const struct wlr_box* rebuild_box
);

#endif
