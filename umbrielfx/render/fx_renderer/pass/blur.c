#include "render/fx_renderer/pass/blur.h"

#include "render/fx_renderer/effect.h"
#include "render/fx_renderer/fx_renderer.h"
#include "render/fx_renderer/pass/capture.h"
#include "render/fx_renderer/pass/color.h"
#include "render/fx_renderer/pass/draw.h"
#include "render/fx_renderer/pass/effect_composite.h"
#include "render/fx_renderer/pass/effect_draw.h"
#include "render/fx_renderer/pass/live_blur.h"
#include "render/fx_renderer/pass/optimized_blur.h"
#include "render/fx_renderer/pass/shell.h"
#include "render/fx_renderer/pass/targets.h"
#include "render/pass.h"
#include "render/tracy.h"
#include "umbrielfx/render/fx_renderer/fx_offscreen_buffers.h"
#include "umbrielfx/types/fx/blur_data.h"

#include <drm_fourcc.h>
#include <math.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/util/log.h>
#include <wlr/util/region.h>

// Initialize the stenciling work. Returns false when the pass target has no
// stencil buffer, in which case no mask is active and stencil_mask_close and
// stencil_mask_fini must be skipped.
//
// Only the rectangles of `area` are cleared: the masked draw tests the
// stencil nowhere else, and every mask clears the pixels it tests before it
// writes, so values another mask left outside them are never read.
static bool stencil_mask_init(struct fx_gles_render_pass* pass, const pixman_region32_t* area) {
  if (!fx_framebuffer_ensure_stencil(pass->buffer)) {
    return false;
  }
  const int width = pass->buffer->buffer->width;
  const int height = pass->buffer->buffer->height;
  int count = 0;
  const pixman_box32_t* rects = pixman_region32_rectangles(area, &count);
  glEnable(GL_SCISSOR_TEST);
  glClearStencil(0);
  for (int i = 0; i < count; i++) {
    const int x1 = rects[i].x1 > 0 ? rects[i].x1 : 0;
    const int y1 = rects[i].y1 > 0 ? rects[i].y1 : 0;
    const int x2 = rects[i].x2 < width ? rects[i].x2 : width;
    const int y2 = rects[i].y2 < height ? rects[i].y2 : height;
    if (x2 > x1 && y2 > y1) {
      // The pass projects with FLIPPED_180, so GL row y is target row y.
      glScissor(x1, y1, x2 - x1, y2 - y1);
      glClear(GL_STENCIL_BUFFER_BIT);
    }
  }
  glDisable(GL_SCISSOR_TEST);
  glEnable(GL_STENCIL_TEST);

  glStencilFunc(GL_ALWAYS, 1, 0xFF);
  glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
  // Disable writing to color buffer
  glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
  return true;
}

// Close the mask
static void stencil_mask_close(bool draw_inside_mask) {
  // Reenable writing to color buffer
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  if (draw_inside_mask) {
    glStencilFunc(GL_EQUAL, 1, 0xFF);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    return;
  }
  glStencilFunc(GL_NOTEQUAL, 1, 0xFF);
  glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
}

// Finish stenciling. The next mask clears the pixels it tests itself.
static void stencil_mask_fini(void) { glDisable(GL_STENCIL_TEST); }

// What a blur draws into the pass target.
struct blur_source {
  struct fx_framebuffer* buffer;
  bool leased; // from the scratch pool, rather than kept with the output
  // `buffer` holds the half-resolution level, and drawing it applies the final upsample.
  bool fused;
  struct blur_data upsample;
  // Full-resolution size the buffer was blurred from, and where the pass target starts in it.
  int width, height, x, y;
};

// True when fx_render_pass_add_texture would draw the full-resolution blur
// level with nothing beyond the alpha, corners, clipped region and blending
// that render_blur_composite reproduces.
static bool
blur_composite_is_copy(const struct fx_gles_render_pass* pass, const struct fx_render_texture_options* options) {
  const struct wlr_render_texture_options* base = &options->base;
  struct wlr_color_primaries srgb;
  wlr_color_primaries_from_named(&srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);
  return !pass->buffer->renderer->split_blur_composite_for_test
      && options->discard_transparent <= 0.0F
      && wlr_fbox_empty(&options->sample_box)
      && base->wait_timeline == NULL
      && (pass->has_color_transform
          || base->transfer_function == 0
          || base->transfer_function == WLR_COLOR_TRANSFER_FUNCTION_SRGB)
      && (base->primaries == NULL || fx_color_primaries_equal(base->primaries, &srgb))
      && (base->luminance_multiplier == NULL || *base->luminance_multiplier == 1.0F);
}

// Draws the final blur upsample from the half-resolution level straight into
// the pass target, with what fx_render_pass_add_texture would apply when
// compositing the full-resolution level: alpha, corners, clipped region,
// blending and the clip.
static void render_blur_composite(
    struct fx_gles_render_pass* pass, struct fx_render_blur_pass_options* fx_options, const struct blur_source* source,
    struct fx_texture* texture
) {
  const struct fx_render_texture_options* tex_options = &fx_options->tex_options;
  const struct wlr_render_texture_options* options = &tex_options->base;
  struct fx_renderer* renderer = pass->buffer->renderer;
  const struct blur_data* blur_data = &source->upsample;

  const bool effects = fx_options->shell != NULL || blur_data_should_parameters_blur_effects(blur_data);
  const bool corners =
      !fx_corner_fradii_is_empty(&tex_options->corners) || clipped_fregion_is_valid(&fx_options->clipped_region);
  struct blur2_composite_shader* shader = fx_options->shell != NULL ? &renderer->shaders.shell_blur.composite
      : effects ? (corners ? &renderer->shaders.blur2_with_effects_composite_corners
                           : &renderer->shaders.blur2_with_effects_composite)
                : (corners ? &renderer->shaders.blur2_composite_corners : &renderer->shaders.blur2_composite);

  const int width = pass->buffer->buffer->width;
  const int height = pass->buffer->buffer->height;
  const struct fx_framebuffer* level = source->buffer;
  const int level_width = level->buffer->width;
  const int level_height = level->buffer->height;
  const struct wlr_box dst_box = {.width = width, .height = height};
  const struct wlr_box* clip_box = wlr_box_empty(tex_options->clip_box) ? &dst_box : tex_options->clip_box;

  TRACY_BOTH_ZONES_START(renderer);
  push_fx_debug(renderer);

  fx_draw_set_blending(options->blend_mode);

  pixman_region32_t clip_region;
  if (options->clip) {
    pixman_region32_init(&clip_region);
    pixman_region32_copy(&clip_region, options->clip);
  } else {
    pixman_region32_init_rect(&clip_region, dst_box.x, dst_box.y, dst_box.width, dst_box.height);
  }
  const struct wlr_box clipped_region_box = fx_options->clipped_region.area;
  struct fx_corner_fradii clipped_region_corners = fx_options->clipped_region.corners;
  fx_draw_clip_region(&clip_region, &clipped_region_box, &clipped_region_corners, fx_options->clipped_region.inside);
  fx_pass_mark_updated(pass, &dst_box, &clip_region);

  struct blur_shader* blur = &shader->blur.base;
  glUseProgram(blur->program);

  glActiveTexture(GL_TEXTURE0);
  glBindTexture(texture->target, texture->tex);
  glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

  glUniform1i(blur->tex, 0);
  glUniform1f(blur->radius, blur_data->radius);
  const int sample_width = fx_blur_level_dim(source->width, 2);
  const int sample_height = fx_blur_level_dim(source->height, 2);
  glUniform4f(
      blur->sample_bounds, 0.5F / level_width, 0.5F / level_height, (sample_width - 0.5F) / level_width,
      (sample_height - 0.5F) / level_height
  );
  glUniform2f(blur->halfpixel, 0.5F / (level_width * 2.0F), 0.5F / (level_height * 2.0F));
  if (effects) {
    glUniform1f(shader->blur.noise, blur_data->noise);
    glUniform1f(shader->blur.brightness, blur_data->brightness);
    glUniform1f(shader->blur.contrast, blur_data->contrast);
    glUniform1f(shader->blur.saturation, blur_data->saturation);
    glUniform1i(shader->blur.linear, fx_pass_linear_sdr_tf(pass));
  }

  fx_draw_bind_region_mask(tex_options, shader->has_region_mask, shader->region_mask, shader->region_mask_matrix);
  glUniform1f(shader->alpha, wlr_render_texture_options_get_alpha(options));
  // The full-resolution level would share the half-resolution level's format.
  glUniform1i(shader->clamp_level, level->drm_format != DRM_FORMAT_ABGR16161616F);
  if (fx_options->shell == NULL && corners) {
    glUniform2f(shader->corners.size, clip_box->width, clip_box->height);
    glUniform2f(shader->corners.position, clip_box->x, clip_box->y);
    uniform_corner_radii_set(&shader->corners.radius, &tex_options->corners);

    glUniform2f(shader->corners.clip_size, clipped_region_box.width, clipped_region_box.height);

    glUniform1i(shader->corners.clip_inside, fx_options->clipped_region.inside);
    glUniform2f(shader->corners.clip_position, clipped_region_box.x, clipped_region_box.y);
    uniform_corner_radii_set(&shader->corners.clip_radius, &clipped_region_corners);
    glUniform1i(shader->corners.corner_shape, renderer->corner_shape);
  }

  fx_draw_set_projection(blur->proj, pass->projection_matrix, &dst_box);
  fx_draw_set_tex_matrix(
      blur->tex_proj, WL_OUTPUT_TRANSFORM_NORMAL,
      &(struct wlr_fbox){
          .x = (double)source->x / level_width,
          .y = (double)source->y / level_height,
          .width = (double)width / level_width,
          .height = (double)height / level_height,
      }
  );

  if (fx_options->shell != NULL) {
    fx_shell_draw(pass, fx_options, &renderer->shaders.shell_blur, &dst_box, &clip_region);
  } else {
    fx_draw_quads(&dst_box, &clip_region, blur->pos_attrib);
  }
  fx_draw_unbind_region_mask(tex_options);
  pixman_region32_fini(&clip_region);

  glBindTexture(texture->target, 0);

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

// Runs a backdrop program over the scene beneath the node into a leased buffer.
static bool acquire_backdrop_source(
    struct fx_gles_render_pass* pass, struct fx_render_blur_pass_options* fx_options, int fallback_support,
    struct blur_source* out
) {
  struct fx_renderer* renderer = pass->buffer->renderer;
  struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  struct fx_effect_composite glass = *fx_options->backdrop;
  const struct fx_effect_shader* shader = glass.shader;
  const float scale = fx_effect_box_scale(&glass.box, &glass.logical_box);
  const int support = fx_effect_shader_backdrop_support(shader, scale);
  bool source_leased = false;
  struct fx_render_blur_pass_options source_options = *fx_options;
  // Sampling covers the full material rectangle, not just its visible clip.
  source_options.tex_options.base.clip = NULL;
  struct fx_framebuffer* source =
      fx_pass_compose_backdrop(pass, &source_options, support > 0 ? support : fallback_support, &source_leased);
  struct fx_framebuffer* blurred = NULL;
  struct wlr_texture* texture = fx_texture_from_buffer(&renderer->wlr_renderer, source->buffer);
  bool ok = texture != NULL;
  if (ok && shader->backdrop_radius > 0 && shader->uses_blur) {
    struct blur_data input_blur = fx_effect_shader_backdrop_blur(shader, scale);
    struct fx_render_blur_pass_options input = *fx_options;
    input.current_buffer = source;
    input.blur_data = &input_blur;
    input.blur_strength = 1.0F;
    pixman_region32_t sample_region;
    pixman_region32_init_rect(&sample_region, glass.box.x, glass.box.y, glass.box.width, glass.box.height);
    wlr_region_expand(&sample_region, &sample_region, (int)ceilf(shader->backdrop_padding * scale));
    input.tex_options.base.clip = &sample_region;
    blurred = fx_blur_buffer(pass, &input, true, NULL);
    pixman_region32_fini(&sample_region);
    if (blurred != NULL) {
      glass.blurred_texture = fx_texture_from_buffer(&renderer->wlr_renderer, blurred->buffer);
    }
    ok = glass.blurred_texture != NULL;
  }
  struct fx_framebuffer* buffer = NULL;
  if (ok) {
    buffer = fx_pass_acquire_scratch(pass, true, pass->buffer->buffer->width, pass->buffer->buffer->height);
    ok = buffer != NULL && fx_material_composite(pass, &glass, texture, buffer);
  }
  if (texture != NULL) {
    wlr_texture_destroy(texture);
  }
  if (glass.blurred_texture != NULL) {
    wlr_texture_destroy(glass.blurred_texture);
  }
  fx_scratch_release(fbos, blurred);
  if (source_leased) {
    fx_scratch_release(fbos, source);
  }
  if (!ok) {
    fx_scratch_release(fbos, buffer);
    return false;
  }
  out->buffer = buffer;
  out->leased = true;
  return true;
}

// Blurs the pass target, or the output's saved unblurred copy when `optimized` is set, into a leased buffer.
static bool acquire_live_source(
    struct fx_gles_render_pass* pass, const struct fx_render_blur_pass_options* fx_options, bool optimized, int padding,
    struct blur_source* out
) {
  struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  struct fx_render_blur_pass_options blur_options = *fx_options;
  bool backdrop_leased = false;
  struct fx_framebuffer* backdrop = NULL;
  if (optimized) {
    // Re-blur the saved non-blurred version of the optimized blur.
    // Isn't as efficient as just using the optimized blur buffer
    blur_options.current_buffer = fbos->optimized_no_blur_buffer;
  } else {
    backdrop = fx_pass_compose_backdrop(pass, fx_options, padding, &backdrop_leased);
    blur_options.current_buffer = backdrop;
  }
  out->buffer = fx_blur_buffer(pass, &blur_options, out->fused, out->fused ? &out->upsample : NULL);
  out->leased = out->buffer != NULL;
  if (backdrop_leased) {
    fx_scratch_release(fbos, backdrop);
  }
  if (fx_options->live_cache == FX_LIVE_BLUR_CACHE_STORE && out->fused && out->buffer != NULL) {
    *fx_options->live_cache_stored = fx_live_blur_store_level(pass, out->buffer, fx_options->live_cache_store);
  }
  return out->buffer != NULL;
}

// Takes a half-resolution level kept with the output, upsampled into a leased buffer unless drawing it applies the
// upsample.
static bool acquire_kept_source(
    struct fx_gles_render_pass* pass, const struct fx_render_blur_pass_options* fx_options,
    const struct blur_data* effective_blur, struct fx_framebuffer* level, struct blur_source* out
) {
  struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  fx_pass_output_size(pass, &out->width, &out->height);
  out->upsample = *effective_blur;
  if (out->fused) {
    out->buffer = level;
    return true;
  }
  const struct wlr_box full_bounds = {0, 0, out->width, out->height};
  struct fx_framebuffer* full_buffer = fx_pass_acquire_scratch(pass, true, full_bounds.width, full_bounds.height);
  if (full_buffer == NULL) {
    return false;
  }
  struct fx_render_blur_pass_options upsample_opts = *fx_options;
  pixman_region32_t shifted_clip;
  pixman_region32_t* clip_for_damage = NULL;
  if (fx_options->tex_options.base.clip != NULL) {
    pixman_region32_init(&shifted_clip);
    pixman_region32_copy(&shifted_clip, fx_options->tex_options.base.clip);
    pixman_region32_translate(&shifted_clip, out->x, out->y);
    clip_for_damage = &shifted_clip;
  }
  pixman_region32_t damage;
  fx_blur_damage_region(
      &damage, clip_for_damage, NULL, blur_data_calc_size(&out->upsample), full_bounds.width, full_bounds.height
  );
  if (clip_for_damage != NULL) {
    pixman_region32_fini(&shifted_clip);
  }
  upsample_opts.current_buffer = level;
  upsample_opts.blur_data = &out->upsample;
  upsample_opts.tex_options.base.transform = WL_OUTPUT_TRANSFORM_NORMAL;
  upsample_opts.tex_options.base.filter_mode = WLR_SCALE_FILTER_BILINEAR;
  upsample_opts.tex_options.base.clip = &damage;
  const bool rendered = fx_blur_render_level(pass, &upsample_opts, 2, 1, &full_bounds, full_buffer);
  pixman_region32_fini(&damage);
  fx_framebuffer_bind(pass->buffer);
  if (!rendered) {
    fx_scratch_release(fbos, full_buffer);
    return false;
  }
  out->buffer = full_buffer;
  out->leased = true;
  return true;
}

// Which pixels of the composite test the stencil or region mask, and which are known to pass.
struct blur_mask {
  bool stencil; // the stencil holds the mask and its test is enabled
  bool split;   // `plain_draw` is drawn on its own, without the mask
  pixman_region32_t mask_draw;
  pixman_region32_t plain_draw;
};

// Draws the options' mask textures into the stencil over `mask_draw`.
static void draw_stencil_mask(
    struct fx_gles_render_pass* pass, const struct fx_render_blur_pass_options* fx_options,
    const pixman_region32_t* mask_draw
) {
  const bool prev_suppress_capture = pass->suppress_capture_draws;
  pass->suppress_capture_draws = true;
  const size_t count = fx_options->mask_texture_count > 0 ? fx_options->mask_texture_count : 1;
  const struct fx_render_texture_options* textures =
      fx_options->mask_texture_count > 0 ? fx_options->mask_textures : &fx_options->tex_options;
  for (size_t i = 0; i < count; i++) {
    struct fx_render_texture_options mask_options = textures[i];
    mask_options.base.clip = mask_draw;
    mask_options.discard_transparent = fx_options->ignore_alpha;
    mask_options.clipped_region = fx_options->clipped_region;
    fx_render_pass_add_texture(pass, &mask_options);
  }
  if (!wlr_box_empty(&fx_options->unmasked_box)) {
    const struct fx_render_rect_options band = {
        .base =
            {
                .box = fx_options->unmasked_box,
                .color = {1, 1, 1, 1},
                .clip = mask_draw,
            },
        .clipped_region = fx_options->clipped_region,
    };
    fx_render_pass_add_rect(pass, &band);
  }
  pass->suppress_capture_draws = prev_suppress_capture;
  stencil_mask_close(true);
}

// Get a stencil of the window ignoring transparent regions. The composite
// draws only inside composite_clip, so only that part is cleared. Pixels the
// mask is known to pass are composited without the stencil, so the stencil is
// cleared and the mask drawn only over the rest.
static void blur_mask_begin(
    struct fx_gles_render_pass* pass, const struct fx_render_blur_pass_options* fx_options,
    const pixman_region32_t* composite_clip, struct blur_mask* mask
) {
  *mask = (struct blur_mask){0};
  pixman_region32_init(&mask->mask_draw);
  pixman_region32_init(&mask->plain_draw);
  const bool has_mask = fx_options->mask_texture_count > 0 || fx_options->tex_options.base.texture != NULL;
  const struct wlr_box* title = &fx_options->unmasked_box;
  if (fx_options->tex_options.region_mask != NULL && !wlr_box_empty(title)) {
    // The title shares the same backdrop and UVs, but the client's mask only applies below it.
    pixman_region32_intersect_rect(&mask->plain_draw, composite_clip, title->x, title->y, title->width, title->height);
    pixman_region32_subtract(&mask->mask_draw, composite_clip, &mask->plain_draw);
    mask->split = true;
    return;
  }
  if (fx_options->ignore_alpha <= 0.0F || !has_mask) {
    return;
  }
  pixman_region32_t clear;
  if (fx_options->mask_pass_region != NULL) {
    pixman_region32_subtract(&mask->mask_draw, composite_clip, fx_options->mask_pass_region);
    pixman_region32_intersect(&mask->plain_draw, composite_clip, fx_options->mask_pass_region);
    pixman_region32_init(&clear);
    pixman_region32_copy(&clear, &mask->mask_draw);
  } else {
    // One clear over the bounding box is cheaper than one per damage rectangle.
    pixman_region32_copy(&mask->mask_draw, composite_clip);
    const pixman_box32_t* bounds = pixman_region32_extents(composite_clip);
    pixman_region32_init_rect(&clear, bounds->x1, bounds->y1, bounds->x2 - bounds->x1, bounds->y2 - bounds->y1);
  }
  // A mask that passes every pixel the composite draws changes nothing.
  if (pixman_region32_not_empty(&mask->mask_draw)) {
    mask->stencil = stencil_mask_init(pass, &clear);
  }
  pixman_region32_fini(&clear);
  if (mask->stencil) {
    draw_stencil_mask(pass, fx_options, &mask->mask_draw);
    mask->split = true;
  }
}

static void blur_mask_finish(struct blur_mask* mask) {
  pixman_region32_fini(&mask->mask_draw);
  pixman_region32_fini(&mask->plain_draw);
  if (mask->stencil) {
    stencil_mask_fini();
  }
}

// Draws the blur over `clip` with the options' region mask.
static void draw_blur_part(
    struct fx_gles_render_pass* pass, struct fx_render_blur_pass_options* fx_options, const struct blur_source* source,
    struct fx_texture* blur_texture, const pixman_region32_t* clip
) {
  struct fx_render_texture_options* tex_options = &fx_options->tex_options;
  tex_options->base.clip = clip;
  if (pixman_region32_empty(clip)) {
    return;
  }
  if (source->fused) {
    render_blur_composite(pass, fx_options, source, blur_texture);
    return;
  }
  const struct wlr_buffer* target = pass->buffer->buffer;
  const struct wlr_buffer* blurred = source->buffer->buffer;
  const int draw_w = target->width < blurred->width ? target->width : blurred->width;
  const int draw_h = target->height < blurred->height ? target->height : blurred->height;
  // Draw the blurred texture
  tex_options->base.dst_box = (struct wlr_box){
      .x = 0,
      .y = 0,
      .width = draw_w,
      .height = draw_h,
  };
  tex_options->base.src_box = (struct wlr_fbox){
      .x = source->x,
      .y = source->y,
      .width = draw_w,
      .height = draw_h,
  };
  tex_options->base.texture = &blur_texture->wlr_texture;
  if (pass->has_color_transform) {
    tex_options->base.transfer_function = WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR;
  }
  // since we're capturing from the fbo, transform will always be normal
  tex_options->base.transform = WL_OUTPUT_TRANSFORM_NORMAL;
  tex_options->clipped_region = fx_options->clipped_region;
  fx_render_pass_add_texture(pass, tex_options);
}

// Draws the blur source over the node's box through its mask.
static void draw_blur_source(
    struct fx_gles_render_pass* pass, struct fx_render_blur_pass_options* fx_options, const struct blur_source* source,
    struct fx_texture* blur_texture
) {
  struct fx_render_texture_options* tex_options = &fx_options->tex_options;
  // Visibility/damage regions can extend beyond the node at fractional
  // output scales. The full-output composite quad must still paint only the
  // original blur box; the expanded blur kernel is sampling support, not ink.
  const pixman_region32_t* original_clip = tex_options->base.clip;
  pixman_region32_t composite_clip;
  pixman_region32_init_rect(
      &composite_clip, tex_options->base.dst_box.x, tex_options->base.dst_box.y, tex_options->base.dst_box.width,
      tex_options->base.dst_box.height
  );
  if (original_clip != NULL) {
    pixman_region32_intersect(&composite_clip, &composite_clip, original_clip);
  }

  struct blur_mask mask;
  blur_mask_begin(pass, fx_options, &composite_clip, &mask);
  draw_blur_part(pass, fx_options, source, blur_texture, mask.split ? &mask.mask_draw : &composite_clip);
  // Draw masked pixels first, then pixels that bypass the stencil or the client region.
  if (mask.split && !pixman_region32_empty(&mask.plain_draw)) {
    if (mask.stencil) {
      glDisable(GL_STENCIL_TEST);
    }
    struct wlr_texture* region_mask = tex_options->region_mask;
    tex_options->region_mask = NULL;
    draw_blur_part(pass, fx_options, source, blur_texture, &mask.plain_draw);
    tex_options->region_mask = region_mask;
  }
  tex_options->base.clip = original_clip;
  blur_mask_finish(&mask);
  pixman_region32_fini(&composite_clip);
}

void fx_render_pass_add_blur(struct fx_gles_render_pass* pass, struct fx_render_blur_pass_options* fx_options) {
  if (fx_options->shell != NULL && fx_options->blur_strength <= 0.0f) {
    fx_shell_fill(pass, fx_options);
    return;
  }
  const bool backdrop = fx_options->backdrop != NULL;
  if (!backdrop && (fx_options->blur_data == NULL || fx_options->blur_strength <= 0.0F)) {
    return;
  }
  const bool has_strength = !backdrop && fx_options->blur_strength < 1.0F;
  struct blur_data effective_blur = {0};
  if (has_strength) {
    effective_blur = blur_data_apply_strength(fx_options->blur_data, fx_options->blur_strength);
  } else if (fx_options->blur_data != NULL) {
    effective_blur = *fx_options->blur_data;
  }
  if (!backdrop && !is_scene_blur_enabled(&effective_blur)) {
    return;
  }
  if (pass->fx_offscreen_buffers == NULL) {
    wlr_log(WLR_ERROR, "FX Pass offscreen buffers not initialized. Skipping blur...");
    return;
  }

  struct fx_renderer* renderer = pass->buffer->renderer;

  TRACY_BOTH_ZONES_START(renderer);
  push_fx_debug(renderer);

  struct blur_source source = {
      .width = pass->buffer->buffer->width,
      .height = pass->buffer->buffer->height,
      // A backdrop program replaces the blur, so the composite always draws its buffer.
      .fused = fx_options->shell != NULL || (!backdrop && blur_composite_is_copy(pass, &fx_options->tex_options)),
  };
  int opt_x, opt_y;
  const bool use_optimized =
      !backdrop && fx_options->use_optimized_blur && fx_optimized_blur_sampleable(pass, has_strength, &opt_x, &opt_y);
  TRACY_ZONE_TEXT_f("Use Optimized Blur: %d", fx_options->use_optimized_blur);
  TRACY_ZONE_TEXT_f("Fused Composite: %d", source.fused);
  bool acquired;
  if (backdrop) {
    acquired = acquire_backdrop_source(pass, fx_options, blur_data_calc_size(&effective_blur), &source);
  } else if (fx_options->live_cache == FX_LIVE_BLUR_CACHE_USE) {
    // The scene checked while planning the frame that the level fits this pass.
    fx_offscreen_buffers_use_live_blur(pass->fx_offscreen_buffers);
    acquired =
        acquire_kept_source(pass, fx_options, &effective_blur, pass->fx_offscreen_buffers->live_blur_level, &source);
  } else if (!use_optimized || has_strength) {
    acquired = acquire_live_source(pass, fx_options, use_optimized, blur_data_calc_size(&effective_blur), &source);
  } else {
    source.x = opt_x;
    source.y = opt_y;
    acquired = acquire_kept_source(
        pass, fx_options, &effective_blur, pass->fx_offscreen_buffers->optimized_blur_buffer, &source
    );
  }
  TRACY_ZONE_TEXT_f("Optimized Blur Successfully Used: %d", acquired && use_optimized);
  struct wlr_texture* texture =
      acquired ? fx_texture_from_buffer(&renderer->wlr_renderer, source.buffer->buffer) : NULL;
  if (texture != NULL) {
    draw_blur_source(pass, fx_options, &source, fx_get_texture(texture));
    wlr_texture_destroy(texture);
  } else {
    pass->animation_failed = true;
  }
  if (source.leased) {
    fx_scratch_release(pass->fx_offscreen_buffers, source.buffer);
  }
  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

void fx_renderer_split_blur_composite_for_test(struct wlr_renderer* renderer, bool split) {
  fx_get_renderer(renderer)->split_blur_composite_for_test = split;
}
