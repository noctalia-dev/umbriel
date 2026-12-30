#ifndef UMBRIELFX_RENDER_PASS_EFFECT_LIGHT_H
#define UMBRIELFX_RENDER_PASS_EFFECT_LIGHT_H

struct fx_effect_composite;
struct fx_effect_draw;
struct fx_gles_render_pass;

// Fills the composite's light cache from a second run of its program over the inputs of `draw`, the run that drew it
// for display. Restores the pass target.
void fx_effect_light_emit(
    struct fx_gles_render_pass* pass, const struct fx_effect_composite* composite, const struct fx_effect_draw* draw
);

#endif
