#ifndef UMBRIELFX_TYPES_SCENE_BACKGROUND_H
#define UMBRIELFX_TYPES_SCENE_BACKGROUND_H

#include "umbrielfx/types/wlr_scene.h"

/**
 * Update an input-transparent black backdrop below node, outside its transforms
 * and captures. box is in layout coordinates; alpha is in [0, 1]. NULL disables
 * it. Refresh after arranging/animating, before rendering. Ancestor clips and
 * owner coverage limit visibility. The backdrop is destroyed with the owner.
 * Returns false on allocation failure.
 */
bool wlr_scene_node_set_dim_behind(struct wlr_scene_node* node, const struct wlr_box* box, float alpha);

// Sets the color painted where no node covers an output. Defaults to opaque
// black. Fully damages every output.
void wlr_scene_set_background_color(struct wlr_scene* scene, const float color[4]);

#endif
