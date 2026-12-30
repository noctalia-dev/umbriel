#ifndef TYPES_SCENE_BORDER_EFFECT_H
#define TYPES_SCENE_BORDER_EFFECT_H

#include "render/fx_renderer/effect.h"
#include "types/scene/render.h"

struct animated_subtree;

// A border effect's result kept between frames, and where it draws on this pass.
struct kept_border_effect {
  // This composite's result may be kept, or was kept by an earlier frame.
  bool keep;
  struct fx_effect_cache_key key;
  struct wlr_box box; // node box in this pass's coordinates
};

// The border node a border slot composites: the node itself, or the single
// enabled border child of a tree (a view's border tree). `hole` comes back in
// buffer coordinates relative to the composite's origin, in unrotated texture axes.
bool scene_border_geometry(
    struct wlr_scene_node* node, int lx, int ly, const struct render_data* data, const struct wlr_box* box,
    struct fx_effect_geometry* geometry
);
// The cache a border slot's composite on this pass emits its light into, or NULL when it emits none.
struct fx_effect_light_cache*
border_effect_light(const struct scene_animation* animation, const struct render_data* data);
// Creates the light cache a capture composition emits into.
void border_effect_prepare_capture_light(struct scene_animation* animation, const struct render_data* data);
// Whether this frame draws the node's border effect straight into the output
// from its kept result: the slot is cacheable here, and the last result
// committed on this output and role was drawn from the inputs the key holds
// now. Damage expansion asks this with the same answer drawing gets, so a
// result kept for one is kept for the other; with a pass it also compares the
// result's format.
bool border_effect_kept(struct scene_animation* animation, const struct render_data* data);
// Draws a damaged border effect from its kept result. When false the caller composites the slot, and `kept` says
// whether to keep that result.
bool draw_kept_border_effect(
    const struct animated_subtree* subtree, const struct render_data* data, struct kept_border_effect* kept
);
// Whether `clip` covers every pixel of the composite that a later frame may
// draw from its kept result: the drawn box within the target, the ancestor
// clip, and the animation's output clip.
bool kept_result_complete(
    const struct animated_subtree* subtree, const struct render_data* data, const struct kept_border_effect* kept,
    const pixman_region32_t* clip
);

#endif
