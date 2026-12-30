#ifndef TYPES_SCENE_DIM_H
#define TYPES_SCENE_DIM_H

#include "umbrielfx/types/scene/background.h"
#include "umbrielfx/types/wlr_scene.h"

// True for the backdrop rect wlr_scene_node_set_dim_behind places, which never takes input.
bool scene_node_is_dim_rect(struct wlr_scene_node* node);

#endif
