#ifndef UMBRIELFX_RENDER_PASS_COLOR_H
#define UMBRIELFX_RENDER_PASS_COLOR_H

#include <stdbool.h>
#include <wlr/render/color.h>
#include <wlr/render/pass.h>

struct fx_gles_render_pass;
struct fx_gradient;

// Decodes an SDR color channel with the pass sdr_tf.
float fx_pass_sdr_to_linear(const struct fx_gles_render_pass* pass, float electrical);
// The pass sdr_tf when the pass works in linear light, or 0 (no transfer
// function) when its target holds encoded values.
enum wlr_color_transfer_function fx_pass_linear_sdr_tf(const struct fx_gles_render_pass* pass);

// Premultiplied compositor colors in the pass target's encoding.
struct wlr_render_color fx_pass_convert_color(struct fx_gles_render_pass* pass, const struct wlr_render_color* color);
// Returns the gradient's own array when it needs no conversion, otherwise an
// allocation the caller frees. NULL on allocation failure.
float* fx_pass_convert_gradient(struct fx_gles_render_pass* pass, const struct fx_gradient* gradient);

bool fx_color_primaries_equal(const struct wlr_color_primaries* a, const struct wlr_color_primaries* b);
void fx_color_matrix_transpose(float out[static 9], const float matrix[static 9]);

#endif
