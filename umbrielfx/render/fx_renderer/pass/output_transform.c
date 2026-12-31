#include "render/fx_renderer/pass/output_transform.h"

#include "render/color.h"
#include "render/fx_renderer/fx_renderer.h"
#include "render/fx_renderer/pass/color.h"
#include "render/fx_renderer/pass/draw.h"
#include "umbrielfx/render/pass.h"
#include "util/matrix.h"

#include <string.h>
#include <time.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/util/log.h>

struct output_transform_state {
  float matrix[9];
  enum wlr_color_transfer_function tf;
  struct wlr_color_transform_lut_3x1d* lut;
  struct wlr_color_transform* icc;
  bool has_matrix;
  bool has_eotf;
};

static bool output_transform_collect(struct output_transform_state* state, struct wlr_color_transform* transform) {
  switch (transform->type) {
  case COLOR_TRANSFORM_MATRIX: {
    if (state->has_matrix || state->has_eotf || state->icc != NULL || state->lut != NULL) {
      return false;
    }
    struct wlr_color_transform_matrix* matrix = wl_container_of(transform, matrix, base);
    fx_color_matrix_transpose(state->matrix, matrix->matrix);
    state->has_matrix = true;
    return true;
  }
  case COLOR_TRANSFORM_INVERSE_EOTF: {
    if (state->has_eotf || state->icc != NULL || state->lut != NULL) {
      return false;
    }
    struct wlr_color_transform_inverse_eotf* eotf = wlr_color_transform_inverse_eotf_from_base(transform);
    state->tf = eotf->tf;
    state->has_eotf = true;
    return true;
  }
  case COLOR_TRANSFORM_LUT_3X1D:
    if (state->lut != NULL) {
      return false;
    }
    state->lut = color_transform_lut_3x1d_from_base(transform);
    return state->lut->dim > 0;
  case COLOR_TRANSFORM_PIPELINE: {
    struct wlr_color_transform_pipeline* pipeline = wl_container_of(transform, pipeline, base);
    for (size_t i = 0; i < pipeline->len; i++) {
      if (!output_transform_collect(state, pipeline->transforms[i])) {
        return false;
      }
    }
    return true;
  }
  case COLOR_TRANSFORM_LCMS2:
    if (state->icc != NULL || state->has_matrix || state->has_eotf || state->lut != NULL) {
      return false;
    }
    state->icc = transform;
    return true;
  }
  return false;
}

static void log_unsupported_output_transform(void) {
  static struct timespec last_log;
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  if (last_log.tv_sec != 0 && now.tv_sec - last_log.tv_sec < 5) {
    return;
  }
  last_log = now;
  wlr_log(WLR_ERROR, "Unsupported output color transform");
}

bool fx_output_transform_resolve(
    struct fx_gles_render_pass* pass, struct fx_renderer* renderer, struct wlr_color_transform* transform
) {
  struct output_transform_state state = {
      .tf = WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR,
  };
  wlr_matrix_identity(state.matrix);
  if (!output_transform_collect(&state, transform)) {
    log_unsupported_output_transform();
    return false;
  }
  memcpy(pass->output_matrix, state.matrix, sizeof(pass->output_matrix));
  pass->output_tf = state.tf;
  if (state.icc != NULL) {
    struct fx_lut_texture* lut = fx_lut_texture_get(renderer, state.icc, false);
    if (lut == NULL) {
      return false;
    }
    pass->output_icc_lut = lut->texture;
    pass->output_icc_lut_dim = lut->dim;
  }
  if (state.lut != NULL) {
    struct fx_lut_texture* lut = fx_lut_texture_get(renderer, &state.lut->base, false);
    if (lut == NULL) {
      return false;
    }
    pass->output_lut = lut->texture;
    pass->output_lut_dim = lut->dim;
  }
  return true;
}

bool fx_output_transform_apply(struct fx_gles_render_pass* pass) {
  if (pass->buffer == pass->output_buffer || !pixman_region32_not_empty(&pass->updated_region)) {
    return true;
  }

  struct fx_renderer* renderer = pass->buffer->renderer;
  struct wlr_texture* wlr_texture = fx_texture_from_buffer(&renderer->wlr_renderer, pass->buffer->buffer);
  if (wlr_texture == NULL) {
    return false;
  }
  struct fx_texture* texture = fx_get_texture(wlr_texture);
  struct output_shader* shader = &renderer->shaders.output;
  struct wlr_box box = {
      .width = pass->output_buffer->buffer->width,
      .height = pass->output_buffer->buffer->height,
  };
  struct wlr_fbox src_box = {
      .width = 1.0,
      .height = 1.0,
  };

  fx_framebuffer_bind(pass->output_buffer);
  glViewport(0, 0, box.width, box.height);
  glDisable(GL_BLEND);
  glDisable(GL_STENCIL_TEST);
  glUseProgram(shader->program);

  glActiveTexture(GL_TEXTURE0);
  glBindTexture(texture->target, texture->tex);
  glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glUniform1i(shader->tex, 0);

  glUniform1i(shader->copy_encoded_sdr, pass->offscreen_composition);
  if (!pass->offscreen_composition) {
    glUniformMatrix3fv(shader->matrix, 1, GL_FALSE, pass->output_matrix);
    glUniform1i(shader->inverse_eotf, pass->output_tf);
    glUniform1i(shader->has_lut, pass->output_lut != 0);
    glUniform1f(shader->lut_dim, pass->output_lut_dim);
    glUniform1f(shader->icc_lut_dim, pass->output_icc_lut_dim);
    if (pass->output_icc_lut != 0) {
      glActiveTexture(GL_TEXTURE2);
      glBindTexture(GL_TEXTURE_2D, pass->output_icc_lut);
      glUniform1i(shader->icc_lut, 2);
    }
    if (pass->output_lut != 0) {
      glActiveTexture(GL_TEXTURE1);
      glBindTexture(GL_TEXTURE_2D, pass->output_lut);
      glUniform1i(shader->lut, 1);
    }
  }

  fx_draw_set_projection(shader->proj, pass->projection_matrix, &box);
  fx_draw_set_tex_matrix(shader->tex_proj, WL_OUTPUT_TRANSFORM_NORMAL, &src_box);
  fx_draw_quads(&box, &pass->updated_region, shader->pos_attrib);

  glActiveTexture(GL_TEXTURE2);
  glBindTexture(GL_TEXTURE_2D, 0);
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, 0);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(texture->target, 0);
  wlr_texture_destroy(wlr_texture);
  return true;
}
