#include "render/fx_renderer/pass/effect_draw.h"

#include "render/fx_renderer/effect.h"
#include "render/fx_renderer/fx_renderer.h"
#include "render/fx_renderer/pass/draw.h"
#include "render/pass.h"
#include "render/tracy.h"
#include "umbrielfx/render/fx_renderer/fx_offscreen_buffers.h"
#include "util/matrix.h"

#include <math.h>
#include <string.h>
#include <wlr/util/transform.h>

// Buffer pixels per logical pixel. Summing both sides keeps the ratio when a
// 90 or 270 degree output swaps the buffer box's width and height.
float fx_effect_box_scale(const struct wlr_box* box, const struct wlr_box* logical_box) {
  const int buffer = box->width + box->height;
  const int logical = logical_box->width + logical_box->height;
  return buffer > 0 && logical > 0 ? (float)buffer / logical : 1.0F;
}

// Grows the node boxes by `expand` logical pixels on every side. The buffer box
// scales by the box's own scale so a fractional output keeps whole pixels.
void fx_effect_expand_boxes(struct wlr_box* box, struct wlr_box* logical_box, int expand) {
  if (expand <= 0) {
    return;
  }
  const float scale = fx_effect_box_scale(box, logical_box);
  const int buffer_expand = (int)ceilf(expand * scale);
  box->x -= buffer_expand;
  box->y -= buffer_expand;
  box->width += 2 * buffer_expand;
  box->height += 2 * buffer_expand;
  logical_box->x -= expand;
  logical_box->y -= expand;
  logical_box->width += 2 * expand;
  logical_box->height += 2 * expand;
}

struct wlr_box fx_effect_composite_drawn_box(const struct wlr_box* box, const struct wlr_box* logical_box, int expand) {
  struct wlr_box drawn = *box;
  struct wlr_box logical = *logical_box;
  fx_effect_expand_boxes(&drawn, &logical, expand);
  return drawn;
}

// Binds the spectrum texture kept with the output's offscreen buffers to unit
// 3, uploading it only when the bands changed. False without those buffers.
static bool
bind_audio_texture(struct fx_gles_render_pass* pass, const struct fx_effect_shader* shader, const float* audio_input) {
  struct fx_offscreen_buffers* output = pass->fx_offscreen_buffers;
  if (output == NULL) {
    return false;
  }
  uint8_t bands[FX_AUDIO_BANDS];
  for (unsigned i = 0; i < FX_AUDIO_BANDS; i++) {
    bands[i] = (uint8_t)lroundf(fminf(1.0F, fmaxf(0.0F, audio_input[i])) * 255.0F);
  }
  glActiveTexture(GL_TEXTURE3);
  if (output->audio_texture == 0) {
    glGenTextures(1, &output->audio_texture);
    glBindTexture(GL_TEXTURE_2D, output->audio_texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, FX_AUDIO_BANDS, 1, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, bands);
  } else {
    glBindTexture(GL_TEXTURE_2D, output->audio_texture);
    if (memcmp(output->audio_bands, bands, sizeof(bands)) != 0) {
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, FX_AUDIO_BANDS, 1, GL_LUMINANCE, GL_UNSIGNED_BYTE, bands);
    }
  }
  memcpy(output->audio_bands, bands, sizeof(bands));
  glUniform1i(shader->audio_tex, 3);
  return true;
}

void fx_effect_draw(
    struct fx_gles_render_pass* pass, const struct fx_effect_composite* composite, const struct fx_effect_draw* draw
) {
  TRACY_BOTH_ZONES_START(pass->buffer->renderer);
  struct fx_effect_shader* shader = composite->shader;
  const struct fx_animation_parameters* parameters = composite->parameters;
  const enum wl_output_transform transform = composite->transform;
  const struct wlr_box* logical_box = &composite->logical_box;
  const int expand = composite->expand;
  struct wlr_texture* wlr_texture = draw->texture;
  const struct wlr_box* source_box = &draw->source_box;
  const struct wlr_box* box = &draw->box;
  struct fx_texture* texture = fx_get_texture(wlr_texture);
  glUseProgram(shader->program);
  fx_effect_shader_bind_parameters(shader, parameters);
  static const float silent_audio[FX_AUDIO_VALUES] = {0};
  const float* audio_input = composite->audio != NULL ? composite->audio : silent_audio;
  if (shader->audio_tex >= 0 && !bind_audio_texture(pass, shader, audio_input)) {
    pass->animation_failed = true;
    TRACY_BOTH_ZONES_END;
    return;
  }
  fx_effect_shader_bind_uniform_data(
      shader, "umbriel_audio_ready", FX_UNIFORM_FLOAT, 1, &audio_input[FX_AUDIO_BANDS], sizeof(*audio_input)
  );
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, texture->tex);
  const GLint filter =
      pass->has_color_transform && !pass->buffer->renderer->exts.half_float_linear ? GL_NEAREST : GL_LINEAR;
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
  glUniform1i(shader->tex, 0);
  if (shader->incoming_tex >= 0) {
    struct wlr_texture* incoming = pass->workspace_incoming != NULL ? pass->workspace_incoming : wlr_texture;
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, fx_get_texture(incoming)->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glUniform1i(shader->incoming_tex, 2);
    glActiveTexture(GL_TEXTURE0);
  }
  glUniform1f(shader->progress, parameters->progress);
  glUniform1f(shader->linear_progress, parameters->linear_progress);
  glUniform1f(shader->direction, parameters->direction);
  const float effect_scale = parameters->scale > 0.0F ? parameters->scale : 1.0F;
  glUniform2f(shader->size, logical_box->width / effect_scale, logical_box->height / effect_scale);
  glUniform2f(
      shader->expand, logical_box->width > 0 ? (float)expand / logical_box->width : 0.0F,
      logical_box->height > 0 ? (float)expand / logical_box->height : 0.0F
  );
  // Uniforms persist on a shared program, so a draw without geometry binds no hole.
  if (shader->kind == FX_EFFECT_BORDER) {
    static const struct fx_effect_geometry no_hole = {0};
    const struct fx_effect_geometry* border = composite->geometry != NULL ? composite->geometry : &no_hole;
    int width = box->width, height = box->height;
    wlr_output_transform_coords(transform, &width, &height);
    struct fx_uniform hole = {.name = "umbriel_border_hole", .type = FX_UNIFORM_VEC4, .count = 1};
    hole.floats[0] = width > 0 ? (float)border->hole.x / width : 0;
    hole.floats[1] = height > 0 ? (float)border->hole.y / height : 0;
    hole.floats[2] = width > 0 ? (float)border->hole.width / width : 0;
    hole.floats[3] = height > 0 ? (float)border->hole.height / height : 0;
    fx_effect_shader_bind_uniform(shader, &hole);
    struct fx_uniform radius = {.name = "umbriel_border_radius", .type = FX_UNIFORM_VEC4, .count = 1};
    for (unsigned i = 0; i < 4; i++) {
      radius.floats[i] = border->radius[i] / (fx_effect_box_scale(box, logical_box) * effect_scale);
    }
    fx_effect_shader_bind_uniform(shader, &radius);
  }
  if (shader->kind == FX_EFFECT_WINDOW || shader->kind == FX_EFFECT_BACKDROP || shader->kind == FX_EFFECT_CURSOR) {
    struct fx_uniform corners = {.name = "umbriel_corner_radius", .type = FX_UNIFORM_VEC4, .count = 1};
    if (composite->corner_radius != NULL) {
      for (unsigned i = 0; i < 4; i++) {
        corners.floats[i] = composite->corner_radius[i] / effect_scale;
      }
    }
    fx_effect_shader_bind_uniform(shader, &corners);
  }
  if (shader->kind == FX_EFFECT_BORDER || shader->kind == FX_EFFECT_WINDOW || shader->kind == FX_EFFECT_CURSOR) {
    struct fx_uniform shape = {
        .name = "umbriel_corner_shape",
        .type = FX_UNIFORM_INT,
        .count = 1,
        .ints = {(int)pass->buffer->renderer->corner_shape}
    };
    fx_effect_shader_bind_uniform(shader, &shape);
  }
  if (shader->kind == FX_EFFECT_CURSOR) {
    struct fx_uniform at = {.name = "umbriel_pointer", .type = FX_UNIFORM_VEC2, .count = 1};
    if (composite->pointer != NULL) {
      memcpy(at.floats, composite->pointer, 2 * sizeof(*composite->pointer));
    }
    fx_effect_shader_bind_uniform(shader, &at);
    const struct fx_cursor_path* pointer_path = composite->pointer_path;
    if (pointer_path != NULL && pointer_path->count > 0) {
      fx_effect_shader_bind_uniform_data(
          shader, "umbriel_pointer_path", FX_UNIFORM_VEC4, pointer_path->count, pointer_path->points,
          sizeof(pointer_path->points)
      );
    }
  }
  glUniform1f(shader->scale, fx_effect_box_scale(box, logical_box) * effect_scale);
  glUniform4fv(shader->random_seed, 1, parameters->random_seed);
  const struct wlr_fbox unit = {.width = 1, .height = 1};
  float uv_matrix[9], inverse[9], sample_matrix[9];
  fx_draw_make_tex_matrix(uv_matrix, transform, &unit);
  matrix_invert(inverse, uv_matrix);
  wlr_matrix_identity(sample_matrix);
  wlr_matrix_translate(
      sample_matrix, (float)source_box->x / wlr_texture->width, (float)source_box->y / wlr_texture->height
  );
  wlr_matrix_scale(
      sample_matrix, (float)source_box->width / wlr_texture->width, (float)source_box->height / wlr_texture->height
  );
  wlr_matrix_multiply(sample_matrix, sample_matrix, inverse);
  glUniformMatrix3fv(shader->tex_proj, 1, GL_FALSE, uv_matrix);
  glUniformMatrix3fv(shader->sample_matrix, 1, GL_FALSE, sample_matrix);
  if (shader->kind == FX_EFFECT_WINDOW || shader->kind == FX_EFFECT_BACKDROP) {
    struct wlr_texture* raw = composite->raw_texture != NULL ? composite->raw_texture : wlr_texture;
    glUniform1i(shader->apply_mask, !composite->mask_disabled);
    glActiveTexture(GL_TEXTURE5);
    glBindTexture(GL_TEXTURE_2D, fx_get_texture(raw)->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glUniform1i(shader->raw_tex, 5);
    wlr_matrix_identity(sample_matrix);
    wlr_matrix_translate(sample_matrix, (float)source_box->x / raw->width, (float)source_box->y / raw->height);
    wlr_matrix_scale(sample_matrix, (float)source_box->width / raw->width, (float)source_box->height / raw->height);
    wlr_matrix_multiply(sample_matrix, sample_matrix, inverse);
    glUniformMatrix3fv(shader->raw_sample_matrix, 1, GL_FALSE, sample_matrix);
    // Restrict new helpers to the declared sampling halo, clipped at the actual
    // scene boundary. Existing umbriel_sample retains its surface-local contract.
    const float padding = shader->backdrop_padding * fx_effect_box_scale(box, logical_box);
    float left = fmaxf(0.5F, source_box->x - padding + 0.5F);
    float top = fmaxf(0.5F, source_box->y - padding + 0.5F);
    float right = fminf(raw->width - 0.5F, source_box->x + source_box->width + padding - 0.5F);
    float bottom = fminf(raw->height - 0.5F, source_box->y + source_box->height + padding - 0.5F);
    glUniform4f(
        shader->backdrop_bounds, left / raw->width, top / raw->height, right / raw->width, bottom / raw->height
    );
    struct wlr_texture* blurred = composite->blurred_texture != NULL ? composite->blurred_texture : raw;
    const float divisor = composite->blurred_texture != NULL ? 2.0F : 1.0F;
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D, fx_get_texture(blurred)->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glUniform1i(shader->blurred_tex, 4);
    wlr_matrix_identity(sample_matrix);
    wlr_matrix_translate(
        sample_matrix, source_box->x / (divisor * blurred->width), source_box->y / (divisor * blurred->height)
    );
    wlr_matrix_scale(
        sample_matrix, source_box->width / (divisor * blurred->width), source_box->height / (divisor * blurred->height)
    );
    wlr_matrix_multiply(sample_matrix, sample_matrix, inverse);
    glUniformMatrix3fv(shader->blurred_sample_matrix, 1, GL_FALSE, sample_matrix);
    glUniform4f(
        shader->blurred_bounds, fmaxf(0.5F, left / divisor) / blurred->width,
        fmaxf(0.5F, top / divisor) / blurred->height, fminf(blurred->width - 0.5F, right / divisor) / blurred->width,
        fminf(blurred->height - 0.5F, bottom / divisor) / blurred->height
    );
    glActiveTexture(GL_TEXTURE0);
  }
  if (shader->previous_tex >= 0) {
    // Without a result yet, the program reads its own input.
    struct wlr_texture* previous_texture = draw->previous_texture;
    struct wlr_box previous_box = *source_box;
    if (previous_texture != NULL) {
      previous_box = (struct wlr_box){.width = previous_texture->width, .height = previous_texture->height};
    } else {
      previous_texture = wlr_texture;
    }
    struct fx_texture* previous = fx_get_texture(previous_texture);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, previous->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glUniform1i(shader->previous_tex, 1);
    wlr_matrix_identity(sample_matrix);
    wlr_matrix_translate(
        sample_matrix, (float)previous_box.x / previous_texture->width, (float)previous_box.y / previous_texture->height
    );
    wlr_matrix_scale(
        sample_matrix, (float)previous_box.width / previous_texture->width,
        (float)previous_box.height / previous_texture->height
    );
    wlr_matrix_multiply(sample_matrix, sample_matrix, inverse);
    glUniformMatrix3fv(shader->previous_sample_matrix, 1, GL_FALSE, sample_matrix);
    glActiveTexture(GL_TEXTURE0);
  }
  fx_draw_set_projection(shader->proj, draw->projection, box);
  if (draw->blend) {
    glEnable(GL_BLEND);
  } else {
    glDisable(GL_BLEND);
  }
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glDisable(GL_STENCIL_TEST);
  if (draw->mark_updated) {
    fx_pass_mark_updated(pass, box, draw->clip);
  }
  fx_draw_quads(box, draw->clip, shader->position);
  if (shader->audio_tex >= 0) {
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
  }
  if (shader->incoming_tex >= 0) {
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
  }
  glBindTexture(GL_TEXTURE_2D, 0);
  if (shader->previous_tex >= 0) {
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
  }
  TRACY_BOTH_ZONES_END;
}
