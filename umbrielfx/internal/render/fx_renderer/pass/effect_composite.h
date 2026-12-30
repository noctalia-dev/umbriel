#ifndef UMBRIELFX_RENDER_PASS_EFFECT_COMPOSITE_H
#define UMBRIELFX_RENDER_PASS_EFFECT_COMPOSITE_H

#include <stdbool.h>

struct fx_effect_composite;
struct fx_framebuffer;
struct fx_gles_render_pass;
struct wlr_texture;

// Runs every pass of the composite's program over `source` and writes the last one into `target`. False, marking the
// pass's effects failed, when an intermediate cannot be allocated.
bool fx_material_composite(
    struct fx_gles_render_pass* pass, const struct fx_effect_composite* composite, struct wlr_texture* source,
    struct fx_framebuffer* target
);

#endif
