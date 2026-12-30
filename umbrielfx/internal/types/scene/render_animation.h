#ifndef TYPES_SCENE_RENDER_ANIMATION_H
#define TYPES_SCENE_RENDER_ANIMATION_H

#include "types/scene/render.h"

#include <pixman.h>

struct fx_renderer;

// The render list entries under one animated node, as this pass draws them.
struct animated_subtree {
  struct scene_animation* animation;
  int x, y;                 // the node in layout coordinates
  pixman_region32_t bounds; // what the subtree draws, in layout coordinates
  // Clips of the node and its ancestors, in buffer coordinates.
  bool has_ancestor_clip;
  pixman_region32_t ancestor_clip;
  // The animation's own output clip, in buffer coordinates.
  bool has_output_clip;
  struct wlr_box output_clip;
  // This frame's damage reaches the node's persistent effect. A persistent slot
  // the damage misses would composite nothing and blank its history.
  bool persistent_damaged;
};

// The outermost animation of `node` below `stop` with a program of `renderer`, or NULL.
struct scene_animation*
outer_animation(struct wlr_scene_node* node, struct wlr_scene_node* stop, struct fx_renderer* renderer);

// Intersects `region` with the subtree's clips.
void animated_subtree_clip(const struct animated_subtree* subtree, pixman_region32_t* region);
// Initializes `clip` to the clips of the node and its ancestors in buffer coordinates. False without any.
bool scene_animation_clip(
    struct wlr_scene_node* node, int lx, int ly, const struct render_data* data, pixman_region32_t* clip
);

// Draws entries `high` down to `low`. The flat render list retains subtree order: contiguous descendants of an
// animated node are captured once, recursively resolving their own effects before compositing the group. Effects on
// `stop` and above it are the caller's.
void render_animated_range(
    struct render_list_entry* entries, int high, int low, struct wlr_scene_node* stop, const struct render_data* data
);

#endif
