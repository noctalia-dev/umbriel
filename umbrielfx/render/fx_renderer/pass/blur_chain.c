#include "render/fx_renderer/fx_renderer.h"
#include "render/fx_renderer/pass/blur.h"
#include "render/fx_renderer/pass/color.h"
#include "render/fx_renderer/pass/draw.h"
#include "render/fx_renderer/pass/targets.h"
#include "render/tracy.h"
#include "umbrielfx/render/effect.h"
#include "umbrielfx/render/fx_renderer/fx_offscreen_buffers.h"
#include "umbrielfx/render/pass.h"
#include "umbrielfx/types/fx/blur_data.h"

#include <stdlib.h>
#include <wlr/util/log.h>
#include <wlr/util/region.h>

int fx_blur_level_dim(int size, int divisor) {
  const int dim = (size + divisor - 1) / divisor;
  return dim > 0 ? dim : 1;
}

void fx_blur_damage_region(
    pixman_region32_t* damage, const pixman_region32_t* clip, const struct wlr_box* fallback, int padding, int width,
    int height
) {
  if (clip != NULL) {
    pixman_region32_init(damage);
    pixman_region32_copy(damage, clip);
  } else if (fallback != NULL) {
    pixman_region32_init_rect(damage, fallback->x, fallback->y, fallback->width, fallback->height);
  } else {
    pixman_region32_init_rect(damage, 0, 0, width, height);
  }
  wlr_region_expand(damage, damage, padding);
  pixman_region32_intersect_rect(damage, damage, 0, 0, width, height);
}

bool fx_blur_render_level(
    struct fx_gles_render_pass* pass, struct fx_render_blur_pass_options* fx_options, int sample_divisor,
    int dst_divisor, const struct wlr_box* full_bounds, struct fx_framebuffer* dst_buffer
) {
  struct fx_render_texture_options* tex_options = &fx_options->tex_options;
  struct wlr_render_texture_options* options = &tex_options->base;
  struct fx_renderer* renderer = pass->buffer->renderer;
  struct blur_data* blur_data = fx_options->blur_data;

  options->texture = renderer->fail_blur_sources_for_test
      ? NULL
      : fx_texture_from_buffer(&renderer->wlr_renderer, fx_options->current_buffer->buffer);
  if (options->texture == NULL) {
    pass->animation_failed = true;
    return false;
  }
  struct fx_texture* texture = fx_get_texture(options->texture);

  TRACY_BOTH_ZONES_START(renderer);
  push_fx_debug(renderer);

  fx_framebuffer_bind(dst_buffer);
  const int dst_w = fx_blur_level_dim(full_bounds->width, dst_divisor);
  const int dst_h = fx_blur_level_dim(full_bounds->height, dst_divisor);
  const struct fx_draw_viewport vp = fx_draw_viewport_begin(pass, dst_w, dst_h);

  /*
   * Render
   */

  const struct wlr_box dst_box = {.width = dst_w, .height = dst_h};
  const struct wlr_fbox src_fbox = {
      .width = (double)dst_w / options->texture->width,
      .height = (double)dst_h / options->texture->height,
  };

  glDisable(GL_BLEND);
  glDisable(GL_STENCIL_TEST);

  const bool downsample = dst_divisor > sample_divisor;
  struct blur_shader* shader = downsample ? &renderer->shaders.blur1 : &renderer->shaders.blur2;
  if (dst_divisor == 1 && blur_data_should_parameters_blur_effects(blur_data)) {
    const struct blur2_with_effects_shader* blur_with_effects_shader = &renderer->shaders.blur2_with_effects;
    shader = &renderer->shaders.blur2_with_effects.base;

    glUseProgram(shader->program);

    glUniform1f(blur_with_effects_shader->noise, blur_data->noise);
    glUniform1f(blur_with_effects_shader->brightness, blur_data->brightness);
    glUniform1f(blur_with_effects_shader->contrast, blur_data->contrast);
    glUniform1f(blur_with_effects_shader->saturation, blur_data->saturation);
    glUniform1i(blur_with_effects_shader->linear, fx_pass_linear_sdr_tf(pass));
  } else {
    glUseProgram(shader->program);
  }

  glActiveTexture(GL_TEXTURE0);
  glBindTexture(texture->target, texture->tex);

  switch (options->filter_mode) {
  case WLR_SCALE_FILTER_BILINEAR:
    glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    break;
  case WLR_SCALE_FILTER_NEAREST:
    abort();
  }

  glUniform1i(shader->tex, 0);
  glUniform1f(shader->radius, blur_data->radius);
  // Reduced blur levels occupy the top-left of their buffer. Clamp to that
  // level's edge texels so the kernel never samples padding past it.
  const int sample_width = fx_blur_level_dim(full_bounds->width, sample_divisor);
  const int sample_height = fx_blur_level_dim(full_bounds->height, sample_divisor);
  glUniform4f(
      shader->sample_bounds, 0.5F / options->texture->width, 0.5F / options->texture->height,
      (sample_width - 0.5F) / options->texture->width, (sample_height - 0.5F) / options->texture->height
  );

  if (downsample) {
    glUniform2f(shader->halfpixel, 0.5F / (options->texture->width / 2.0F), 0.5F / (options->texture->height / 2.0F));
  } else {
    glUniform2f(shader->halfpixel, 0.5F / (options->texture->width * 2.0F), 0.5F / (options->texture->height * 2.0F));
  }

  fx_draw_set_projection(shader->proj, pass->projection_matrix, &dst_box);
  fx_draw_set_tex_matrix(shader->tex_proj, options->transform, &src_fbox);

  fx_draw_quads(&dst_box, options->clip, shader->pos_attrib);

  glBindTexture(texture->target, 0);
  fx_draw_viewport_end(pass, &vp);
  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;

  wlr_texture_destroy(options->texture);

  fx_options->current_buffer = dst_buffer;
  return true;
}

struct fx_framebuffer* fx_blur_buffer(
    struct fx_gles_render_pass* pass, struct fx_render_blur_pass_options* fx_options, bool skip_final_upsample,
    struct blur_data* final_upsample
) {
  if (pass->fx_offscreen_buffers == NULL) {
    wlr_log(WLR_ERROR, "FX Pass offscreen buffers not initialized. Skipping getting blur...");
    return NULL;
  }

  struct fx_render_blur_pass_options local_options = *fx_options;
  fx_options = &local_options;

  struct fx_renderer* renderer = pass->buffer->renderer;
  struct wlr_box buffer_bounds = {
      0, 0, fx_options->current_buffer->buffer->width, fx_options->current_buffer->buffer->height
  };

  // We don't want to affect the reference blur_data
  struct blur_data blur_data = blur_data_apply_strength(fx_options->blur_data, fx_options->blur_strength);
  if (fx_options->blur_strength <= 0 || !is_scene_blur_enabled(&blur_data)) {
    return NULL;
  }
  fx_options->blur_data = &blur_data;

  struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  const int half_w = fx_blur_level_dim(buffer_bounds.width, 2);
  const int half_h = fx_blur_level_dim(buffer_bounds.height, 2);
  const bool need_swapped = blur_data.num_passes > 1;
  const int swap_w = fx_blur_level_dim(buffer_bounds.width, 4);
  const int swap_h = fx_blur_level_dim(buffer_bounds.height, 4);
  struct fx_framebuffer* half_buf = fx_pass_acquire_scratch(pass, true, half_w, half_h);
  struct fx_framebuffer* swap_buf = need_swapped ? fx_pass_acquire_scratch(pass, true, swap_w, swap_h) : NULL;
  struct fx_framebuffer* full_buf =
      !skip_final_upsample ? fx_pass_acquire_scratch(pass, true, buffer_bounds.width, buffer_bounds.height) : NULL;
  if (half_buf == NULL || (need_swapped && swap_buf == NULL) || (!skip_final_upsample && full_buf == NULL)) {
    fx_scratch_release(fbos, half_buf);
    fx_scratch_release(fbos, swap_buf);
    fx_scratch_release(fbos, full_buf);
    return NULL;
  }

  // The clip and current buffer are already in physical render-target
  // coordinates. The incoming transform belongs to the optional surface mask
  // and must not rotate either the full-framebuffer samples or their damage.
  fx_options->tex_options.base.transform = WL_OUTPUT_TRANSFORM_NORMAL;

  pixman_region32_t damage;
  fx_blur_damage_region(
      &damage, fx_options->tex_options.base.clip, NULL, blur_data_calc_size(&blur_data), buffer_bounds.width,
      buffer_bounds.height
  );

  // damage region will be scaled, make a temp
  pixman_region32_t scaled_damage;
  pixman_region32_init(&scaled_damage);

  fx_options->tex_options.base.src_box = (struct wlr_fbox){
      0,
      0,
      buffer_bounds.width,
      buffer_bounds.height,
  };
  fx_options->tex_options.base.dst_box = buffer_bounds;
  // Clip the blur to the damage
  fx_options->tex_options.base.clip = &scaled_damage;
  // Artifacts with NEAREST filter
  fx_options->tex_options.base.filter_mode = WLR_SCALE_FILTER_BILINEAR;

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f(
      "dst_box (WxH, X, Y): %dx%d, %d, %d", fx_options->tex_options.base.dst_box.width,
      fx_options->tex_options.base.dst_box.height, fx_options->tex_options.base.dst_box.x,
      fx_options->tex_options.base.dst_box.y
  );
  TRACY_ZONE_TEXT_f(
      "clip_box (WxH, X, Y): %dx%d, %d, %d", fx_options->tex_options.clip_box->width,
      fx_options->tex_options.clip_box->height, fx_options->tex_options.clip_box->x, fx_options->tex_options.clip_box->y
  );
  TRACY_ZONE_TEXT_f(
      "Corners (TL, TR, BL, BR): %f, %f, %f, %f", fx_options->corners.top_left, fx_options->corners.top_right,
      fx_options->corners.bottom_left, fx_options->corners.bottom_right
  );
  TRACY_ZONE_TEXT_f(
      "src_box (WxH, X, Y): %lfx%lf, %lf, %lf", fx_options->tex_options.base.src_box.width,
      fx_options->tex_options.base.src_box.height, fx_options->tex_options.base.src_box.x,
      fx_options->tex_options.base.src_box.y
  );
  TRACY_ZONE_TEXT_f("Ignore Alpha: %f", fx_options->ignore_alpha);
  TRACY_ZONE_TEXT_f("Discard Transparent: %f", fx_options->tex_options.discard_transparent);
  TRACY_ZONE_TEXT_f("Use Optimized Blur: %d", fx_options->use_optimized_blur);
  TRACY_ZONE_TEXT_f("Blur Options:");
  TRACY_ZONE_TEXT_f("\tNum Blur Passes: %d", fx_options->blur_data->num_passes);
  TRACY_ZONE_TEXT_f("\tBlur Radius: %f", fx_options->blur_data->radius);
  TRACY_ZONE_TEXT_f("\tBrightness: %f", fx_options->blur_data->brightness);
  TRACY_ZONE_TEXT_f("\tContrast: %f", fx_options->blur_data->contrast);
  TRACY_ZONE_TEXT_f("\tNoise: %f", fx_options->blur_data->noise);
  TRACY_ZONE_TEXT_f("\tSaturation: %f", fx_options->blur_data->saturation);
  push_fx_debug(renderer);

  bool rendered = true;
  // Downscale
  for (int i = 0; rendered && i < blur_data.num_passes; ++i) {
    wlr_region_scale(&scaled_damage, &damage, 1.0F / (1 << (i + 1)));
    struct fx_framebuffer* dst = fx_options->current_buffer == half_buf ? swap_buf : half_buf;
    rendered = fx_blur_render_level(pass, fx_options, 1 << i, 1 << (i + 1), &buffer_bounds, dst);
  }

  // Upscale
  const int last_upsample = skip_final_upsample ? 1 : 0;
  for (int i = blur_data.num_passes - 1; rendered && i >= last_upsample; --i) {
    // when upsampling we make the region twice as big; the final pass also applies the blur effects
    wlr_region_scale(&scaled_damage, &damage, 1.0F / (1 << i));
    struct fx_framebuffer* dst = i == 0 ? full_buf : (fx_options->current_buffer == half_buf ? swap_buf : half_buf);
    rendered = fx_blur_render_level(pass, fx_options, 1 << (i + 1), 1 << i, &buffer_bounds, dst);
  }
  if (final_upsample != NULL) {
    *final_upsample = blur_data;
  }

  pixman_region32_fini(&scaled_damage);

  pixman_region32_fini(&damage);

  // Bind back to the default buffer
  fx_framebuffer_bind(pass->buffer);

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;

  struct fx_framebuffer* result = rendered ? fx_options->current_buffer : NULL;
  if (half_buf != result) {
    fx_scratch_release(fbos, half_buf);
  }
  if (swap_buf != result) {
    fx_scratch_release(fbos, swap_buf);
  }
  if (full_buf != result) {
    fx_scratch_release(fbos, full_buf);
  }
  return result;
}

void fx_renderer_fail_blur_sources_for_test(struct wlr_renderer* renderer, bool fail) {
  fx_get_renderer(renderer)->fail_blur_sources_for_test = fail;
}
