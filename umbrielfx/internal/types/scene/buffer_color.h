#ifndef TYPES_SCENE_BUFFER_COLOR_H
#define TYPES_SCENE_BUFFER_COLOR_H

#include "umbrielfx/types/wlr_scene.h"

// Whether the buffer's content needs a conversion that its named transfer function and primaries do not describe.
bool scene_buffer_has_custom_color(const struct wlr_scene_buffer* scene_buffer);

#endif
