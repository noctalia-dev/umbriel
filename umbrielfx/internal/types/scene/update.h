#ifndef TYPES_SCENE_UPDATE_H
#define TYPES_SCENE_UPDATE_H

#include "umbrielfx/types/wlr_scene.h"

void scene_node_note_update(struct wlr_scene_node* node);

// Emits the input listeners of node and its ancestors: what the node accepts
// as input changed without a visual update.
void scene_node_note_input(struct wlr_scene_node* node);

void scene_batch_update(struct wlr_scene* scene, const pixman_region32_t* update, const pixman_region32_t* damage);

#endif
