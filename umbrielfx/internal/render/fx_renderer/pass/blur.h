#ifndef UMBRIELFX_RENDER_PASS_BLUR_H
#define UMBRIELFX_RENDER_PASS_BLUR_H

#include <pixman.h>
#include <stdbool.h>
#include <wlr/util/box.h>

struct blur_data;
struct fx_framebuffer;
struct fx_gles_render_pass;
struct fx_render_blur_pass_options;

// The size of a full-size extent at a blur level that is `divisor` times smaller.
int fx_blur_level_dim(int size, int divisor);

// Expands clip by the blur kernel and clamps it to the target. With no clip the
// fallback box bounds the damage, and with neither the whole target is damaged:
// a caller that has a dst box pays only for the kernel halo around it.
void fx_blur_damage_region(
    pixman_region32_t* damage, const pixman_region32_t* clip, const struct wlr_box* fallback, int padding, int width,
    int height
);

// Renders one blur level for the damaged clip into dst_buffer and advances
// fx_options->current_buffer. full_bounds is the unscaled source size divided
// by sample_divisor / dst_divisor. The full-size level also applies the blur
// effects. False when the source cannot be sampled, which draws nothing.
bool fx_blur_render_level(
    struct fx_gles_render_pass* pass, struct fx_render_blur_pass_options* fx_options, int sample_divisor,
    int dst_divisor, const struct wlr_box* full_bounds, struct fx_framebuffer* dst_buffer
);

// Blurs the fx_options current_buffer content and returns a leased scratch
// framebuffer (caller must release via fx_scratch_release), or NULL when the
// blur parameters reach 0 or a level cannot be rendered. When skip_final_upsample is true, the returned
// framebuffer holds the half-resolution level and the caller performs the final
// upsample; final_upsample (when non-NULL) receives strength-adjusted parameters.
struct fx_framebuffer* fx_blur_buffer(
    struct fx_gles_render_pass* pass, struct fx_render_blur_pass_options* fx_options, bool skip_final_upsample,
    struct blur_data* final_upsample
);

#endif
