#include "render/color.h"
#include "render/egl.h"
#include "render/fx_renderer/fx_renderer.h"
#include "render/fx_renderer/pass/color.h"
#include "render/fx_renderer/pass/draw.h"
#include "render/pass.h"
#include "render/tracy.h"
#include "util/matrix.h"

#include <GLES2/gl2ext.h>
#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>
#include <unistd.h>
#include <wlr/render/drm_syncobj.h>
#include <wlr/util/log.h>

// Source decode selectors shared with tex.frag; they extend wlroots'
// wlr_color_transfer_function values, which stop at BT.1886.
#define FX_TRANSFER_FUNCTION_POWER 32
#define FX_TRANSFER_FUNCTION_LUT 64
#define FX_TRANSFER_FUNCTION_ICC_LUT 128

struct fx_render_texture_options fx_render_texture_options_default(const struct wlr_render_texture_options* base) {
  struct fx_render_texture_options options = {
      .corners = {0},
      .discard_transparent = 0.0F,
      .clip_box = NULL,
      .clipped_region = {0},
  };
  memcpy(&options.base, base, sizeof(*base));
  return options;
}

static void draw_texture(
    struct fx_gles_render_pass* pass, const struct fx_render_texture_options* fx_options,
    const pixman_region32_t* clip_region
) {
  const struct wlr_render_texture_options* options = &fx_options->base;
  struct fx_renderer* renderer = pass->buffer->renderer;
  struct fx_texture* texture = fx_get_texture(options->texture);

  struct tex_shader* shader = NULL;

  const bool has_sampling_clip = !wlr_fbox_empty(&fx_options->sampling_clip_box);
  bool use_effects = has_sampling_clip
      || !fx_corner_fradii_is_empty(&fx_options->corners)
      || clipped_fregion_is_valid(&fx_options->clipped_region);
  // A non-empty sample box selects the clamp variant. Everything else runs
  // the same fetch as before the clamp existed, so a driver only ever sees
  // the extra uniform on fractionally cropped surfaces. Clamping in every
  // fetch caused constant flicker and tearing on NVIDIA.
  bool use_clamp = !wlr_fbox_empty(&fx_options->sample_box);
  switch (texture->target) {
  case GL_TEXTURE_2D:
    if (texture->has_alpha) {
      shader = use_clamp ? (use_effects ? &renderer->shaders.tex_clamp_effects_rgba : &renderer->shaders.tex_clamp_rgba)
                         : (use_effects ? &renderer->shaders.tex_effects_rgba : &renderer->shaders.tex_rgba);
    } else {
      shader = use_clamp ? (use_effects ? &renderer->shaders.tex_clamp_effects_rgbx : &renderer->shaders.tex_clamp_rgbx)
                         : (use_effects ? &renderer->shaders.tex_effects_rgbx : &renderer->shaders.tex_rgbx);
    }
    break;
  case GL_TEXTURE_EXTERNAL_OES:
    // EGL_EXT_image_dma_buf_import_modifiers requires
    // GL_OES_EGL_image_external
    assert(renderer->exts.OES_egl_image_external);
    shader = use_clamp ? (use_effects ? &renderer->shaders.tex_clamp_effects_ext : &renderer->shaders.tex_clamp_ext)
                       : (use_effects ? &renderer->shaders.tex_effects_ext : &renderer->shaders.tex_ext);
    break;
  default:
    abort();
  }

  struct wlr_box dst_box;
  struct wlr_fbox src_fbox;
  wlr_render_texture_options_get_src_box(options, &src_fbox);
  wlr_render_texture_options_get_dst_box(options, &dst_box);
  float alpha = wlr_render_texture_options_get_alpha(options);

  const struct wlr_box* clip_box = &dst_box;
  if (!wlr_box_empty(fx_options->clip_box)) {
    clip_box = fx_options->clip_box;
  }

  src_fbox.x /= options->texture->width;
  src_fbox.y /= options->texture->height;
  src_fbox.width /= options->texture->width;
  src_fbox.height /= options->texture->height;

  // Texel centers of the first and last sampleable texel, so a clamped
  // coordinate lands on a texel rather than between two.
  const struct wlr_fbox sample_box = fx_options->sample_box;
  const float sample_bounds[4] = {
      (sample_box.x + 0.5) / options->texture->width,
      (sample_box.y + 0.5) / options->texture->height,
      (sample_box.x + sample_box.width - 0.5) / options->texture->width,
      (sample_box.y + sample_box.height - 0.5) / options->texture->height,
  };

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f("dst_box (WxH, X, Y): %dx%d, %d, %d", dst_box.width, dst_box.height, dst_box.x, dst_box.y);
  TRACY_ZONE_TEXT_f("clip_box (WxH, X, Y): %dx%d, %d, %d", clip_box->width, clip_box->height, clip_box->x, clip_box->y);
  TRACY_ZONE_TEXT_f("src_box (WxH, X, Y): %lfx%lf, %lf, %lf", src_fbox.width, src_fbox.height, src_fbox.x, src_fbox.y);
  TRACY_ZONE_TEXT_f(
      "Shader Type: %s",
      use_effects ? (shader == &renderer->shaders.tex_effects_rgba       ? "Effects RGBA"
                         : shader == &renderer->shaders.tex_effects_rgbx ? "Effects RGBX"
                                                                         : "Effects EXT")
                  : (shader == &renderer->shaders.tex_rgba       ? "RGBA"
                         : shader == &renderer->shaders.tex_rgbx ? "RGBX"
                                                                 : "EXT")
  );
  push_fx_debug(renderer);

  bool has_alpha = texture->has_alpha || alpha < 1.0 || use_effects || fx_options->region_mask != NULL;
  TRACY_ZONE_TEXT_f("Has Alpha: %d", has_alpha);
  fx_draw_set_blending(!has_alpha ? WLR_RENDER_BLEND_MODE_NONE : options->blend_mode);

  fx_pass_mark_updated(pass, &dst_box, clip_region);

  glUseProgram(shader->program);

  // A curve the named enum cannot express decodes through an exponent or a
  // 3x1D or ICC LUT. These are resolved before the source texture binds, so a LUT
  // upload cannot disturb unit 0.
  const bool source_power = fx_options->transfer_function_power > 0.0F;
  struct wlr_color_transform* decode = fx_options->decode_transform;
  const bool source_icc = decode != NULL && decode->type == COLOR_TRANSFORM_LCMS2;
  struct fx_lut_texture* source_lut = NULL;
  if (source_icc || (decode != NULL && decode->type == COLOR_TRANSFORM_LUT_3X1D)) {
    source_lut = fx_lut_texture_get(renderer, decode, true);
  }
  if (fx_options->decode_transform != NULL && source_lut == NULL && !renderer->content_decode_fallback_logged) {
    renderer->content_decode_fallback_logged = true;
    wlr_log(WLR_ERROR, "Cannot apply the content decode transform; content decodes through the frame's SDR curve");
  }

  glActiveTexture(GL_TEXTURE0);
  glBindTexture(texture->target, texture->tex);

  switch (options->filter_mode) {
  case WLR_SCALE_FILTER_BILINEAR:
    glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    break;
  case WLR_SCALE_FILTER_NEAREST:
    glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    break;
  }

  glUniform1i(shader->tex, 0);
  glUniform1f(shader->alpha, alpha);

  struct wlr_color_primaries primaries_srgb;
  wlr_color_primaries_from_named(&primaries_srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);
  const float lum_multiplier = options->luminance_multiplier != NULL ? *options->luminance_multiplier : 1.0F;
  const bool primaries_passthrough =
      options->primaries == NULL || fx_color_primaries_equal(options->primaries, &primaries_srgb);
  // Only untagged content inherits the pass's SDR curve. Explicit sRGB is
  // the piecewise curve requested by compound_power_2_4 in color-management-v1.
  enum wlr_color_transfer_function source_tf = options->transfer_function;
  if (source_tf == 0) {
    source_tf = pass->sdr_tf;
  }
  const enum wlr_color_transfer_function target_tf =
      pass->has_color_transform ? WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR : pass->sdr_tf;
  const bool color_passthrough = source_tf == target_tf
      && primaries_passthrough
      && lum_multiplier == 1.0F
      && !fx_options->map_hdr_to_sdr
      && !source_power
      && source_lut == NULL;

  float primaries_matrix[9];
  if (primaries_passthrough) {
    wlr_matrix_identity(primaries_matrix);
  } else {
    float matrix[9];
    color_primaries_transform_relative_colorimetric(options->primaries, &primaries_srgb, matrix);
    fx_color_matrix_transpose(primaries_matrix, matrix);
  }
  const int lut_tf = source_icc ? FX_TRANSFER_FUNCTION_ICC_LUT : FX_TRANSFER_FUNCTION_LUT;
  const int decode_tf = source_power ? FX_TRANSFER_FUNCTION_POWER : source_lut != NULL ? lut_tf : 0;
  glUniform1i(shader->source_tf, color_passthrough ? 0 : decode_tf != 0 ? decode_tf : (int)source_tf);
  glUniform1f(shader->source_tf_power, source_power ? fx_options->transfer_function_power : 1.0F);
  // Set even without a LUT: GLES rejects a draw whose samplerExternalOES tex
  // and sampler2D source_lut share a unit.
  glUniform1i(shader->source_lut, 2);
  if (source_lut != NULL) {
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, source_lut->texture);
    glUniform1f(shader->source_lut_dim, source_lut->dim);
    glActiveTexture(GL_TEXTURE0);
  }
  glUniformMatrix3fv(shader->primaries_matrix, 1, GL_FALSE, primaries_matrix);
  glUniform1f(shader->lum_multiplier, lum_multiplier);
  glUniform2f(
      shader->source_luminances, fx_options->luminances != NULL ? fx_options->luminances->min : 0.01F,
      fx_options->luminances != NULL ? fx_options->luminances->max : 100.0F
  );
  glUniform1i(shader->target_tf, color_passthrough ? 0 : target_tf);
  glUniform1i(shader->map_hdr_to_sdr, fx_options->map_hdr_to_sdr);

  fx_draw_bind_region_mask(fx_options, shader->has_region_mask, shader->region_mask, shader->region_mask_matrix);
  glUniform1f(shader->discard_transparent, fx_options->discard_transparent);
  if (use_clamp) {
    glUniform4f(shader->sample_bounds, sample_bounds[0], sample_bounds[1], sample_bounds[2], sample_bounds[3]);
  }

  if (use_effects) {
    struct fx_corner_fradii corners = fx_options->corners;
    const struct wlr_box clipped_region_box = fx_options->clipped_region.area;
    struct fx_corner_fradii clipped_region_corners = fx_options->clipped_region.corners;

    if (has_sampling_clip) {
      glUniform2f(shader->effects.size, fx_options->sampling_clip_box.width, fx_options->sampling_clip_box.height);
      glUniform2f(shader->effects.position, fx_options->sampling_clip_box.x, fx_options->sampling_clip_box.y);
    } else {
      glUniform2f(shader->effects.size, clip_box->width, clip_box->height);
      glUniform2f(shader->effects.position, clip_box->x, clip_box->y);
    }
    uniform_corner_radii_set(&shader->effects.radius, &corners);

    glUniform2f(shader->effects.clip_size, clipped_region_box.width, clipped_region_box.height);

    glUniform1i(shader->effects.clip_inside, fx_options->clipped_region.inside);
    glUniform2f(shader->effects.clip_position, clipped_region_box.x, clipped_region_box.y);
    uniform_corner_radii_set(&shader->effects.clip_radius, &clipped_region_corners);
    glUniform1i(shader->effects.corner_shape, renderer->corner_shape);
  }

  fx_draw_set_projection(shader->proj, pass->projection_matrix, &dst_box);
  if (!wlr_fbox_empty(&fx_options->sampling_box)) {
    const struct wlr_fbox sampling_box = fx_options->sampling_box;
    float tex_matrix[9];
    fx_draw_make_tex_matrix(tex_matrix, options->transform, &src_fbox);
    // Rasterize whole pixels, but map their centers through the continuous
    // rectangle. Refitting the texture to dst_box makes stationary details
    // wobble when opposite edges round on different frames.
    wlr_matrix_translate(
        tex_matrix, (dst_box.x - sampling_box.x) / sampling_box.width,
        (dst_box.y - sampling_box.y) / sampling_box.height
    );
    wlr_matrix_scale(tex_matrix, dst_box.width / sampling_box.width, dst_box.height / sampling_box.height);
    glUniformMatrix3fv(shader->tex_proj, 1, GL_FALSE, tex_matrix);
  } else {
    fx_draw_set_tex_matrix(shader->tex_proj, options->transform, &src_fbox);
  }

  fx_draw_quads(&dst_box, clip_region, shader->pos_attrib);

  glBindTexture(texture->target, 0);
  fx_draw_unbind_region_mask(fx_options);
  if (source_lut != NULL) {
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
  }

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

// Adds the part of region under the box's rounded corners to corner_region.
static void collect_corners(
    pixman_region32_t* corner_region, const pixman_region32_t* region, const struct wlr_box* box,
    const struct fx_corner_fradii* corners
) {
  if (fx_corner_fradii_is_empty(corners)) {
    return;
  }
  pixman_region32_t box_corners;
  pixman_region32_init(&box_corners);
  pixman_region32_intersect_rect(&box_corners, region, box->x, box->y, box->width, box->height);
  fx_draw_clip_region(&box_corners, box, corners, false);
  pixman_region32_union(corner_region, corner_region, &box_corners);
  pixman_region32_fini(&box_corners);
}

void fx_render_pass_add_texture(struct fx_gles_render_pass* pass, const struct fx_render_texture_options* fx_options) {
  if (fx_get_texture(fx_options->base.texture)->capture_blocked) {
    pass->capture_blocked = true;
    return;
  }

  // Wait once here: a rounded texture takes two draws.
  if (fx_options->base.wait_timeline != NULL) {
    struct wlr_egl* egl = pass->buffer->renderer->egl;
    int sync_file_fd =
        wlr_drm_syncobj_timeline_export_sync_file(fx_options->base.wait_timeline, fx_options->base.wait_point);
    if (sync_file_fd < 0) {
      return;
    }

    EGLSyncKHR sync = wlr_egl_create_sync(egl, sync_file_fd);
    close(sync_file_fd);
    if (sync == EGL_NO_SYNC_KHR) {
      return;
    }

    bool ok = wlr_egl_wait_sync(egl, sync);
    wlr_egl_destroy_sync(egl, sync);
    if (!ok) {
      return;
    }
  }

  struct wlr_box dst_box;
  wlr_render_texture_options_get_dst_box(&fx_options->base, &dst_box);
  const struct wlr_box* clip_box = wlr_box_empty(fx_options->clip_box) ? &dst_box : fx_options->clip_box;
  const struct clipped_fregion* clipped_region = &fx_options->clipped_region;

  pixman_region32_t region;
  if (fx_options->base.clip) {
    pixman_region32_init(&region);
    pixman_region32_copy(&region, fx_options->base.clip);
  } else {
    pixman_region32_init_rect(&region, dst_box.x, dst_box.y, dst_box.width, dst_box.height);
  }
  const struct wlr_fbox* sampling_clip = &fx_options->sampling_clip_box;
  const bool has_sampling_clip = !wlr_fbox_empty(sampling_clip);
  // Pixels the clip covers in full. A fractional clip only partly covers those along its edges.
  struct wlr_box covered_box = *clip_box;
  if (has_sampling_clip) {
    const int left = (int)floor(sampling_clip->x);
    const int top = (int)floor(sampling_clip->y);
    const int right = (int)ceil(sampling_clip->x + sampling_clip->width);
    const int bottom = (int)ceil(sampling_clip->y + sampling_clip->height);
    pixman_region32_intersect_rect(&region, &region, left, top, right - left, bottom - top);
    covered_box.x = (int)ceil(sampling_clip->x);
    covered_box.y = (int)ceil(sampling_clip->y);
    covered_box.width = MAX(0, (int)floor(sampling_clip->x + sampling_clip->width) - covered_box.x);
    covered_box.height = MAX(0, (int)floor(sampling_clip->y + sampling_clip->height) - covered_box.y);
  } else if (!fx_corner_fradii_is_empty(&fx_options->corners)) {
    // Corner antialiasing extends outside the rounding rectangle. A corner
    // box inside a larger texture must still confine content to its raster edges.
    pixman_region32_intersect_rect(&region, &region, clip_box->x, clip_box->y, clip_box->width, clip_box->height);
  }
  fx_draw_clip_region(&region, &clipped_region->area, &clipped_region->corners, clipped_region->inside);

  // Only the corners and fractional edges need the rounding shader. The rest is fully covered, so
  // it draws with the plain one, unblended when the texture is opaque.
  pixman_region32_t corner_region;
  pixman_region32_init(&corner_region);
  if (has_sampling_clip) {
    pixman_region32_t covered;
    pixman_region32_init_rect(&covered, covered_box.x, covered_box.y, covered_box.width, covered_box.height);
    pixman_region32_subtract(&corner_region, &region, &covered);
    pixman_region32_fini(&covered);
  }
  collect_corners(&corner_region, &region, &covered_box, &fx_options->corners);
  collect_corners(&corner_region, &region, &clipped_region->area, &clipped_region->corners);
  pixman_region32_subtract(&region, &region, &corner_region);

  if (!pixman_region32_empty(&region)) {
    struct fx_render_texture_options plain_options = *fx_options;
    plain_options.corners = (struct fx_corner_fradii){0};
    plain_options.clipped_region = (struct clipped_fregion){0};
    plain_options.sampling_clip_box = (struct wlr_fbox){0};
    draw_texture(pass, &plain_options, &region);
  }
  if (!pixman_region32_empty(&corner_region)) {
    draw_texture(pass, fx_options, &corner_region);
  }
  pixman_region32_fini(&corner_region);
  pixman_region32_fini(&region);
}

bool fx_render_pass_read_to_buffer(
    struct fx_gles_render_pass* pass, pixman_region32_t* _region, struct fx_framebuffer* dst_buffer,
    struct fx_framebuffer* src_buffer
) {
  if (!_region || !pixman_region32_not_empty(_region)) {
    return true;
  }
  bool copied = false;
  TRACY_BOTH_ZONES_START(pass->buffer->renderer);

  pixman_region32_t region;
  pixman_region32_init(&region);
  pixman_region32_copy(&region, _region);

  struct fx_renderer* renderer = pass->buffer->renderer;
  struct wlr_texture* src_tex = renderer->fail_target_copies_for_test
      ? NULL
      : fx_texture_from_buffer(&renderer->wlr_renderer, src_buffer->buffer);
  if (src_tex == NULL) {
    goto done;
  }

  const int dst_w = dst_buffer->buffer->width;
  const int dst_h = dst_buffer->buffer->height;
  const int src_w = src_buffer->buffer->width;
  const int src_h = src_buffer->buffer->height;
  const int copy_w = dst_w < src_w ? dst_w : src_w;
  const int copy_h = dst_h < src_h ? dst_h : src_h;

  // These buffers hold whatever the pass target holds, so the copy must not
  // convert anything. In two-pass mode that is linear light: leaving the
  // transfer function unset would make the texture path treat the source as
  // sRGB-encoded and decode it, darkening the copied region on every hop.
  // EXT_LINEAR selects the identity conversion.
  struct wlr_render_texture_options options = {
      .texture = src_tex,
      .clip = &region,
      .transform = WL_OUTPUT_TRANSFORM_NORMAL,
      .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      // A 1:1 copy: bilinear taps blend in the empty texels next to a partial
      // region at large coordinates, and on 10-bit and FP16 targets that error
      // compounds across frames into a stripe along the region's edge.
      .filter_mode = WLR_SCALE_FILTER_NEAREST,
      .dst_box =
          (struct wlr_box){
              .x = 0,
              .y = 0,
              .width = copy_w,
              .height = copy_h,
          },
      .src_box = (struct wlr_fbox){
          .x = 0,
          .y = 0,
          .width = copy_w,
          .height = copy_h,
      },
  };
  if (pass->has_color_transform) {
    options.transfer_function = WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR;
  }

  // Draw onto the dst_buffer. Only the pass target feeds the output
  // transform, so a copy into an offscreen buffer must not extend the
  // region that gets copied out at submit time.
  const bool suppress_updated = pass->suppress_updated;
  const bool suppress_capture = pass->suppress_capture_draws;
  const struct fx_draw_viewport vp = fx_draw_viewport_begin(pass, copy_w, copy_h);
  pass->suppress_updated = suppress_updated || dst_buffer != pass->buffer;
  pass->suppress_capture_draws = suppress_capture || dst_buffer != pass->buffer;
  fx_framebuffer_bind(dst_buffer);
  wlr_render_pass_add_texture(&pass->base, &options);
  pass->suppress_updated = suppress_updated;
  pass->suppress_capture_draws = suppress_capture;
  wlr_texture_destroy(src_tex);

  // Bind back to the main WLR buffer
  fx_framebuffer_bind(pass->buffer);
  fx_draw_viewport_end(pass, &vp);
  copied = true;

done:
  pass->animation_failed |= !copied;
  TRACY_BOTH_ZONES_END;

  pixman_region32_fini(&region);
  return copied;
}

void fx_renderer_fail_target_copies_for_test(struct wlr_renderer* renderer, bool fail) {
  fx_get_renderer(renderer)->fail_target_copies_for_test = fail;
}
