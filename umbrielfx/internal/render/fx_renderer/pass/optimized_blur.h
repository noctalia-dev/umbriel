#ifndef UMBRIELFX_RENDER_PASS_OPTIMIZED_BLUR_H
#define UMBRIELFX_RENDER_PASS_OPTIMIZED_BLUR_H

#include <stdbool.h>

struct fx_gles_render_pass;

// Whether a consumer drawing into the pass target can sample the output's optimized blur. The target's origin in the
// cached buffer comes back in out_x and out_y; `reblur` is for a consumer that blurs the saved unblurred copy again,
// which needs a target aligned with it.
bool fx_optimized_blur_sampleable(const struct fx_gles_render_pass* pass, bool reblur, int* out_x, int* out_y);

#endif
