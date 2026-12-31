#ifndef UMBRIELFX_TYPES_SCENE_UPDATE_H
#define UMBRIELFX_TYPES_SCENE_UPDATE_H

#include "umbrielfx/types/wlr_scene.h"

/**
 * Listen for visual updates to this node or its descendants. The event data
 * points to the changed node. Frame callback requests without visual changes
 * emit nothing. Changes to ancestors are not observed. A visual change may
 * emit more than once. Remove the listener before destroying this node, and
 * do not destroy or reparent the changed node from the callback.
 * Returns false if the observer cannot be allocated.
 */
bool wlr_scene_node_add_update_listener(struct wlr_scene_node* node, struct wl_listener* listener);

// Defers the visibility, output membership, and damage work of every node
// update until the matching umbrielfx_scene_end_update_batch(), which does it
// once over the union of what changed. A layout pass that moves many nodes
// then walks the scene once instead of once per change. Batches nest, and
// only the outermost end flushes. Visibility, output membership, and damage
// are stale until then, so nothing may render the scene in between.
void umbrielfx_scene_begin_update_batch(struct wlr_scene* scene);
void umbrielfx_scene_end_update_batch(struct wlr_scene* scene);

#endif
