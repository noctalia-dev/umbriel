#ifndef TYPES_SCENE_OUTPUT_REPEAT_H
#define TYPES_SCENE_OUTPUT_REPEAT_H

#include "umbrielfx/types/wlr_scene.h"

struct wlr_output_state;

// Keeps `buffer`, the composition the output just committed, for a frame that changes nothing. NULL drops it.
void scene_output_set_repeat_buffer(struct wlr_scene_output* scene_output, struct wlr_buffer* buffer);
// Whether nothing changed since the last committed composition, for example
// only the cursor plane moved, so that buffer can be presented again. KMS still
// needs a commit to move the plane, but composing an identical frame costs a
// render pass and, on NVIDIA, a driver wait for it. `gamma_lut` is the LUT a
// shader would apply.
bool scene_output_can_repeat(
    const struct wlr_scene_output* scene_output, const struct wlr_output_state* state,
    const struct wlr_scene_output_state_options* options, const struct wlr_color_transform* gamma_lut
);

#endif
