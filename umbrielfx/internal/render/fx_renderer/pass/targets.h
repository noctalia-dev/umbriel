#ifndef UMBRIELFX_RENDER_PASS_TARGETS_H
#define UMBRIELFX_RENDER_PASS_TARGETS_H

#include <stdbool.h>
#include <stdint.h>

struct fx_framebuffer;
struct fx_gles_render_pass;
struct fx_renderer;

// Returns the DRM format that offscreen effect buffers should use for an
// output buffer format.
uint32_t fx_effect_buffer_format(struct fx_renderer* renderer, uint32_t output_format, bool linear, bool alpha);
uint32_t fx_pass_offscreen_format(const struct fx_gles_render_pass* pass, bool alpha);
void fx_pass_output_size(const struct fx_gles_render_pass* pass, int* out_w, int* out_h);

// Leases a buffer from the output's scratch pool; return it with
// fx_scratch_release. Leaves the pass target bound. On failure returns NULL and
// marks the pass's effects failed.
struct fx_framebuffer* fx_pass_acquire_scratch(struct fx_gles_render_pass* pass, bool alpha, int width, int height);

// Allocates or reuses the buffer kept in *slot at the requested size. Leaves the pass target bound. On failure returns
// NULL and marks the pass's effects failed.
struct fx_framebuffer* fx_pass_ensure_buffer(
    struct fx_gles_render_pass* pass, struct fx_framebuffer** slot, bool alpha, int width, int height
);

#endif
