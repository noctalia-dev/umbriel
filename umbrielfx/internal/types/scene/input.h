#ifndef TYPES_SCENE_INPUT_H
#define TYPES_SCENE_INPUT_H

#include "umbrielfx/types/wlr_scene.h"

#include <pixman.h>

// Whether hit tests pass through the node: it or an ancestor is `excluded` or input transparent.
bool scene_node_input_hidden(struct wlr_scene_node* node, const struct wlr_scene_node* excluded);
// Maps the layout point in `x` and `y` to the node's own coordinates through its presentation. False when the point
// is outside the node, or clipped away and so belongs to whatever is below. The node is at (lx, ly), and `clip`
// intersects every clip above and on it, or is NULL.
bool scene_node_map_point(
    struct wlr_scene_node* node, int lx, int ly, const pixman_region32_t* clip, double* x, double* y
);
// Whether a node other than a buffer takes input at a point in its own coordinates.
bool scene_node_shape_accepts_point(struct wlr_scene_node* node, double x, double y);

#endif
