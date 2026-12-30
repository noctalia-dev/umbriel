#include "render/fx_renderer/pass/color.h"

#include "umbrielfx/render/pass.h"

#include <math.h>

float fx_pass_sdr_to_linear(const struct fx_gles_render_pass* pass, float electrical) {
  electrical = fmaxf(electrical, 0.0F);
  if (pass->sdr_tf == WLR_COLOR_TRANSFER_FUNCTION_GAMMA22) {
    return powf(electrical, 2.2F);
  }
  return electrical <= 0.04045F ? electrical / 12.92F : powf((electrical + 0.055F) / 1.055F, 2.4F);
}

enum wlr_color_transfer_function fx_pass_linear_sdr_tf(const struct fx_gles_render_pass* pass) {
  return pass->has_color_transform ? pass->sdr_tf : 0;
}

static float color_to_linear_premult(const struct fx_gles_render_pass* pass, float electrical, float alpha) {
  return alpha == 0.0F ? 0.0F : fx_pass_sdr_to_linear(pass, electrical / alpha) * alpha;
}

struct wlr_render_color fx_pass_convert_color(struct fx_gles_render_pass* pass, const struct wlr_render_color* color) {
  if (!pass->has_color_transform) {
    return *color;
  }
  return (struct wlr_render_color){
      .r = color_to_linear_premult(pass, color->r, color->a),
      .g = color_to_linear_premult(pass, color->g, color->a),
      .b = color_to_linear_premult(pass, color->b, color->a),
      .a = color->a,
  };
}

bool fx_color_primaries_equal(const struct wlr_color_primaries* a, const struct wlr_color_primaries* b) {
  return a->red.x == b->red.x
      && a->red.y == b->red.y
      && a->green.x == b->green.x
      && a->green.y == b->green.y
      && a->blue.x == b->blue.x
      && a->blue.y == b->blue.y
      && a->white.x == b->white.x
      && a->white.y == b->white.y;
}

void fx_color_matrix_transpose(float out[static 9], const float matrix[static 9]) {
  out[0] = matrix[0];
  out[1] = matrix[3];
  out[2] = matrix[6];
  out[3] = matrix[1];
  out[4] = matrix[4];
  out[5] = matrix[7];
  out[6] = matrix[2];
  out[7] = matrix[5];
  out[8] = matrix[8];
}
