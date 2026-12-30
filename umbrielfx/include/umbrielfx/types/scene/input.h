#ifndef UMBRIELFX_TYPES_SCENE_INPUT_H
#define UMBRIELFX_TYPES_SCENE_INPUT_H

#include "umbrielfx/types/wlr_scene.h"

/**
 * Listen for changes to what this node or its descendants accept as input that
 * come without a visual update, such as a surface commit that changes only its
 * input region or a change of input transparency. They damage nothing. The
 * event data points to the changed node.
 * The same rules as for update listeners apply.
 * Returns false if the observer cannot be allocated.
 */
bool wlr_scene_node_add_input_listener(struct wlr_scene_node* node, struct wl_listener* listener);

/** Let hit tests pass through this subtree while leaving it visible. */
bool wlr_scene_node_set_input_transparent(struct wlr_scene_node* node, bool transparent);

/** Hit-test while ignoring a subtree, without changing scene visibility or damage. */
struct wlr_scene_node* wlr_scene_node_at_excluding(
    struct wlr_scene_node* node, double lx, double ly, double* nx, double* ny, const struct wlr_scene_node* excluded
);

#endif
