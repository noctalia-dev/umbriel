#ifndef UMBRIELFX_RENDER_PASS_LIVE_BLUR_H
#define UMBRIELFX_RENDER_PASS_LIVE_BLUR_H

#include <pixman.h>
#include <stdbool.h>

struct fx_framebuffer;
struct fx_gles_render_pass;
struct fx_render_blur_pass_options;

// The kept live blur level the options ask to composite, marked used by this frame, or NULL when the blur has to be
// computed.
struct fx_framebuffer*
fx_live_blur_kept_level(struct fx_gles_render_pass* pass, const struct fx_render_blur_pass_options* fx_options);

// Keeps the texels the options ask for of a freshly blurred half-resolution level, and reports whether it did.
void fx_live_blur_store_level(
    struct fx_gles_render_pass* pass, const struct fx_render_blur_pass_options* fx_options, struct fx_framebuffer* level
);

#endif
