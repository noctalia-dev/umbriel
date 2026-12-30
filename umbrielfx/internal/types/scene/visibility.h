#ifndef TYPES_SCENE_VISIBILITY_H
#define TYPES_SCENE_VISIBILITY_H

#include "types/scene/effects.h"
#include "umbrielfx/types/wlr_scene.h"

// The part of the node that hides what is below it, at (x, y): the node's own opaque region where its presentation,
// clips and rounded corners leave it whole. `effects` is the scene's effect state, NULL when it has none.
void scene_node_opaque_region(
    const struct scene_effects* effects, struct wlr_scene_node* node, int x, int y, pixman_region32_t* opaque
);

// Whether occluders above the node must not cull it: its effect samples covered texels, or freezes history and must
// still capture its first frame under an opaque snapshot.
bool scene_effect_keeps_input(const struct scene_animation* animation);

// Returns to `visible`, within `update_region`, what the node samples of the layers below it: the kernel of a live
// blur, or the support of a backdrop program. `animation` is the effect over the node.
void scene_node_reveal_samples(
    struct wlr_scene* scene, struct wlr_scene_node* node, const struct scene_animation* animation,
    const pixman_region32_t* update_region, pixman_region32_t* visible
);

#endif
