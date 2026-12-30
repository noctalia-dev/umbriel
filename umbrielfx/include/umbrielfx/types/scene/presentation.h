#ifndef UMBRIELFX_TYPES_SCENE_PRESENTATION_H
#define UMBRIELFX_TYPES_SCENE_PRESENTATION_H

#include "umbrielfx/types/wlr_scene.h"

/**
 * Apply a fractional presentation correction to this node and its descendants.
 * Translation is in node-local logical coordinates, before ancestor transforms.
 * Logical positions and sizes are unchanged. Identity (0, 0, 1, 1) clears it.
 * Returns false on allocation failure.
 */
bool wlr_scene_node_set_fractional_transform(
    struct wlr_scene_node* node, double x, double y, double scale_x, double scale_y
);

/**
 * Store a rigid 1:1 fractional translation on `node`. Physical output rounding
 * shifts the resting integer box by round(offset * scale) so sizes stay
 * invariant across slides, scrolls, and pure moves without affecting mixed
 * resize+move motions. Returns false on allocation failure.
 */
bool wlr_scene_node_set_fractional_translation(struct wlr_scene_node* node, double x, double y);

/** Map a layout-coordinate box through this node's effective presentation without rounding. */
void wlr_scene_node_get_presentation_box(
    struct wlr_scene_node* node, const struct wlr_box* box, struct wlr_fbox* presented
);

/**
 * Freeze the source's effective presentation, including ancestor corrections,
 * onto a snapshot. Their local origins present at the same layout point.
 * Compensates for the snapshot parent's transform. Returns false on allocation failure.
 */
bool wlr_scene_node_copy_fractional_transform_for_snapshot(struct wlr_scene_node* node, struct wlr_scene_node* source);

#endif
