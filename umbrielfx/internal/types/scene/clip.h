#ifndef TYPES_SCENE_CLIP_H
#define TYPES_SCENE_CLIP_H

#include "umbrielfx/types/wlr_scene.h"

bool scene_node_logical_clip(struct wlr_scene_node* node, int lx, int ly, pixman_region32_t* region);

bool scene_node_local_clip(struct wlr_scene_node* node, int lx, int ly, pixman_region32_t* region);

bool scene_node_ancestor_clip(struct wlr_scene_node* node, int lx, int ly, pixman_region32_t* acc);

#endif
