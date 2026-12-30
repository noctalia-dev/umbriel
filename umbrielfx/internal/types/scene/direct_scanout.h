#ifndef TYPES_SCENE_DIRECT_SCANOUT_H
#define TYPES_SCENE_DIRECT_SCANOUT_H

#include "types/scene/render.h"
#include "umbrielfx/types/scene/direct_scanout.h"

struct wlr_output_state;

// The first reason this frame composites instead of trying its topmost entry on the primary plane, or
// WLR_SCENE_DIRECT_SCANOUT_ACTIVE when it may try. `render_gamma_lut` is set when a shader applies the gamma LUT.
enum wlr_scene_direct_scanout_status scene_output_scanout_status(
    const struct render_data* data, const struct wlr_output_state* state,
    const struct wlr_scene_output_state_options* options, bool render_gamma_lut
);
// The same for the entry itself: an effect or presentation draws it, it is no buffer, or a clip crops it.
enum wlr_scene_direct_scanout_status
scene_entry_scanout_status(const struct render_list_entry* entry, const struct render_data* data);

#endif
