#ifndef TYPES_SCENE_OUTPUT_COLOR_H
#define TYPES_SCENE_OUTPUT_COLOR_H

#include "umbrielfx/types/wlr_scene.h"

struct wlr_output_image_description;

bool scene_output_hdr_white_point_active(
    const struct wlr_scene_output* scene_output, const struct wlr_output_image_description* description
);

void scene_output_update_hdr_white_point_cursor(
    struct wlr_scene_output* scene_output, const struct wlr_output_image_description* description, bool enabled
);

#endif
