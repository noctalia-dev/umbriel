#ifndef TYPES_SCENE_CAST_SHADOW_H
#define TYPES_SCENE_CAST_SHADOW_H

#include "types/scene/render.h"

struct scene_effects;

// A caster captured for a shadow and kept for drawing the animated node itself, later in the same range. The
// texture and its scratch buffer belong to the pass until fx_render_pass_release_shadow_caster.
struct shadow_cached_capture {
  struct wlr_scene_node* node;
  struct wlr_box box;
  struct wlr_texture* texture;
};

// A shape-preserving border effect leaves the window its regular shadow, so a
// shadow that is cast for another reason leaves out what the effect draws.
bool shadow_omits_border_effect(const struct scene_animation* animation);
// Draws the shadow entry from what its source draws. `cached` takes the caster when the range draws it again. False
// when the shadow keeps its analytic form.
bool render_animation_shadow(
    struct render_list_entry* entry, int shadow_index, struct wlr_scene_node* outer_stop,
    const struct render_data* data, struct shadow_cached_capture* cached
);
// Draws the animated node from its cached caster and releases that.
void draw_cached_caster(
    struct shadow_cached_capture* cached, struct scene_animation* animation, const struct render_data* data
);
// A cast shadow follows what its source draws, so damage to the source also changes the shadow it casts: the
// damage at the shadow's offset, as far as the blur spreads it. `damage` is the output's commit damage.
bool damage_cast_shadows(
    struct wlr_scene_output* scene_output, const struct scene_effects* effects, const struct render_data* data,
    pixman_region32_t* damage
);

#endif
