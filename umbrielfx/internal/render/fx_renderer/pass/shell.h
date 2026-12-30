#ifndef UMBRIELFX_RENDER_PASS_SHELL_H
#define UMBRIELFX_RENDER_PASS_SHELL_H

#include <pixman.h>
#include <wlr/util/box.h>

struct fx_gles_render_pass;
struct fx_render_blur_pass_options;
struct shell_composite_shader;

// Draws the options' shell material with `shader`, which must be in use with its blur and projection inputs set.
void fx_shell_draw(
    struct fx_gles_render_pass* pass, const struct fx_render_blur_pass_options* options,
    const struct shell_composite_shader* shader, const struct wlr_box* dst, const pixman_region32_t* clip
);
// Draws the shell material without a blurred backdrop.
void fx_shell_fill(struct fx_gles_render_pass* pass, const struct fx_render_blur_pass_options* options);

#endif
