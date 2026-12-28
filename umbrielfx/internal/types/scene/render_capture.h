#ifndef TYPES_SCENE_RENDER_CAPTURE_H
#define TYPES_SCENE_RENDER_CAPTURE_H

#include "types/scene/render.h"

void scene_capture_extents(struct wlr_scene_node* node, struct wlr_box* box);

void reset_capture_outputs(struct wlr_scene_node* node, struct wlr_scene_output* output);

bool render_capture_exclusion(struct render_data* data, const struct wlr_scene_output_state_options* options);

bool capture_list_has_blur(struct wlr_scene_output* scene_output, struct wlr_box box);

#endif
