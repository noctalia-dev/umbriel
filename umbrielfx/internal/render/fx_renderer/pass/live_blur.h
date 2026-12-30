#ifndef UMBRIELFX_RENDER_PASS_LIVE_BLUR_H
#define UMBRIELFX_RENDER_PASS_LIVE_BLUR_H

#include <pixman.h>
#include <stdbool.h>

struct fx_framebuffer;
struct fx_gles_render_pass;

// Keeps `texels` of a freshly blurred half-resolution level for later frames. False when they were not kept.
bool fx_live_blur_store_level(
    struct fx_gles_render_pass* pass, struct fx_framebuffer* level, pixman_region32_t* texels
);

#endif
