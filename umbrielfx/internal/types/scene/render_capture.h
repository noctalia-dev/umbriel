#ifndef TYPES_SCENE_RENDER_CAPTURE_H
#define TYPES_SCENE_RENDER_CAPTURE_H

#include "types/scene/render.h"

void scene_capture_extents(struct wlr_scene_node* node, struct wlr_box* box);

void reset_capture_outputs(struct wlr_scene_node* node, struct wlr_scene_output* output);

struct scene_output_effects;

// The frame's unfiltered composition for captures.
struct capture_composition {
  bool unfiltered; // compose it before the display
  bool failed;     // captures of this frame must read nothing
};

// Decides whether the frame composes for a capture, and releases what the last capture kept once none is pending.
// Creates the output's effect state in `output_effects` when a composition needs it.
struct capture_composition scene_output_begin_capture(
    struct wlr_scene_output* scene_output, const struct wlr_scene_output_state_options* options, bool in_place_visible,
    struct scene_output_effects** output_effects
);
// Renders the frame's compositions: first the unfiltered capture when there is one, saved as the effect capture, then
// the display over it. Returns whether the software cursors are already drawn, which leaves the frame without output
// effects.
bool scene_output_render_compositions(
    const struct wlr_scene_output_state_options* options, struct render_data* data,
    struct scene_output_effects* output_effects, struct capture_composition* capture
);
// Whether drawing the buffer now emits its output_sample event. Records buffers that a capture composition samples.
bool render_emits_sample(struct wlr_scene_buffer* scene_buffer, const struct render_data* data);

bool capture_list_has_blur(struct wlr_scene_output* scene_output, struct wlr_box box);

#endif
