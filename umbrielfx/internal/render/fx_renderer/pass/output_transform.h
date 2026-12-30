#ifndef UMBRIELFX_RENDER_PASS_OUTPUT_TRANSFORM_H
#define UMBRIELFX_RENDER_PASS_OUTPUT_TRANSFORM_H

#include <stdbool.h>

struct fx_gles_render_pass;
struct fx_renderer;
struct wlr_color_transform;

// Resolves `transform` into the pass's output matrix, transfer function and LUT textures. The textures belong to the
// transform (see fx_lut_texture_get), which the pass references until submit. False when the output shader cannot
// express it or a LUT cannot be uploaded.
bool fx_output_transform_resolve(
    struct fx_gles_render_pass* pass, struct fx_renderer* renderer, struct wlr_color_transform* transform
);

// Writes the composition target into the output buffer where the pass updated it. Leaves the output buffer bound.
bool fx_output_transform_apply(struct fx_gles_render_pass* pass);

#endif
