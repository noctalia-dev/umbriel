#include "render/fx_renderer/fx_renderer.h"
#include "render/fx_renderer/pass/color.h"
#include "render/fx_renderer/pass/draw.h"
#include "render/pass.h"
#include "render/tracy.h"

#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <wlr/util/log.h>

struct fx_render_rect_options fx_render_rect_options_default(const struct wlr_render_rect_options* base) {
  struct fx_render_rect_options options = {
      .base = *base,
      .clipped_region = {
          .area = {.0, .0, .0, .0},
          .corners = {0},
      },
  };
  return options;
}

void fx_render_pass_add_rect(struct fx_gles_render_pass* pass, const struct fx_render_rect_options* fx_options) {
  const struct wlr_render_rect_options* options = &fx_options->base;

  struct fx_renderer* renderer = pass->buffer->renderer;

  const struct wlr_render_color converted_color = fx_pass_convert_color(pass, &options->color);
  const struct wlr_render_color* color = &converted_color;
  struct wlr_box box;
  struct wlr_buffer* wlr_buffer = pass->buffer->buffer;
  wlr_render_rect_options_get_box(options, wlr_buffer, &box);

  const bool should_clip = clipped_fregion_is_valid(&fx_options->clipped_region);

  enum wlr_render_blend_mode blend_mode =
      (color->a == 1.0 && !should_clip) ? WLR_RENDER_BLEND_MODE_NONE : options->blend_mode;
  const bool use_fast_clear = blend_mode == WLR_RENDER_BLEND_MODE_NONE
      && // includes check for `should_clip`
      options->clip == NULL
      && box.x == 0
      && box.y == 0
      && box.width == wlr_buffer->width
      && box.height == wlr_buffer->height;

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f("Box (WxH, X, Y): %dx%d, %d, %d", box.width, box.height, box.x, box.y);
  TRACY_ZONE_TEXT_f("Color RGBA: %f, %f, %f, %f", color->r, color->g, color->b, color->a);
  TRACY_ZONE_TEXT_f("Use fast clear optimization: %d", use_fast_clear);

  push_fx_debug(renderer);
  if (use_fast_clear) {
    fx_pass_mark_updated(pass, &box, NULL);
    glClearColor(color->r, color->g, color->b, color->a);
    glClear(GL_COLOR_BUFFER_BIT);
    renderer->stats.rect_pixels += (uint64_t)box.width * (uint64_t)box.height;
  } else {
    const struct wlr_box* clipped_region_box = &fx_options->clipped_region.area;
    const struct fx_corner_fradii* clipped_region_corners = &fx_options->clipped_region.corners;

    TRACY_ZONE_TEXT_f(
        "Clip Box (WxH, X, Y): %dx%d, %d, %d", clipped_region_box->width, clipped_region_box->height,
        clipped_region_box->x, clipped_region_box->y
    );
    TRACY_ZONE_TEXT_f(
        "Clip Box Corners (TL, TR, BL, BR): %f, %f, %f, %f", clipped_region_corners->top_left,
        clipped_region_corners->top_right, clipped_region_corners->bottom_left, clipped_region_corners->bottom_right
    );

    pixman_region32_t clip_region;
    if (options->clip) {
      pixman_region32_init(&clip_region);
      pixman_region32_copy(&clip_region, options->clip);
    } else {
      pixman_region32_init_rect(&clip_region, box.x, box.y, box.width, box.height);
    }

    fx_draw_clip_region(&clip_region, clipped_region_box, clipped_region_corners, fx_options->clipped_region.inside);
    fx_pass_mark_updated(pass, &box, &clip_region);

    fx_draw_set_blending(blend_mode);
    struct quad_shader* shader = should_clip ? &renderer->shaders.quad_clip : &renderer->shaders.quad;
    glUseProgram(shader->program);
    fx_draw_set_projection(shader->proj, pass->projection_matrix, &box);
    glUniform4f(shader->color, color->r, color->g, color->b, color->a);
    if (should_clip) {
      glUniform2f(shader->effects.clip_size, clipped_region_box->width, clipped_region_box->height);
      glUniform1i(shader->effects.clip_inside, fx_options->clipped_region.inside);
      glUniform2f(shader->effects.clip_position, clipped_region_box->x, clipped_region_box->y);
      uniform_corner_radii_set(&shader->effects.clip_radius, clipped_region_corners);
      glUniform1i(shader->effects.corner_shape, renderer->corner_shape);
    }
    renderer->stats.rect_pixels += fx_draw_quads(&box, &clip_region, shader->pos_attrib);

    pixman_region32_fini(&clip_region);
  }

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

void fx_render_pass_add_rect_grad(
    struct fx_gles_render_pass* pass, const struct fx_render_rect_grad_options* fx_options
) {
  const struct wlr_render_rect_options* options = &fx_options->base;

  struct fx_renderer* renderer = pass->buffer->renderer;

  if (renderer->shaders.quad_grad.max_len <= fx_options->gradient.count) {
    struct quad_grad_shader next = {0};
    if (!link_quad_grad_program(&next, fx_options->gradient.count + 1)) {
      wlr_log(
          WLR_ERROR, "Could not link quad gradient shader for max_len=%d; skipping gradient draw",
          fx_options->gradient.count + 1
      );
      return;
    }
    glDeleteProgram(renderer->shaders.quad_grad.program);
    renderer->shaders.quad_grad = next;
  }

  struct wlr_box box;
  struct wlr_buffer* wlr_buffer = pass->buffer->buffer;
  wlr_render_rect_options_get_box(options, wlr_buffer, &box);
  float* gradient_colors = fx_pass_convert_gradient(pass, &fx_options->gradient);
  if (gradient_colors == NULL) {
    return;
  }
  fx_pass_mark_updated(pass, &box, options->clip);

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f("Box (WxH, X, Y): %dx%d, %d, %d", box.width, box.height, box.x, box.y);
  TRACY_ZONE_TEXT_f("Gradient:");
  TRACY_ZONE_TEXT_f("\tNum Colors: %d", fx_options->gradient.count);
  TRACY_ZONE_TEXT_f("\tBlend: %d", fx_options->gradient.blend);
  TRACY_ZONE_TEXT_f("\tDegree: %f", fx_options->gradient.degree);
  TRACY_ZONE_TEXT_f(
      "\tType: %s",
      fx_options->gradient.linear == 1       ? "Linear"
          : fx_options->gradient.linear == 2 ? "Conic"
                                             : "Unknown"
  );
  TRACY_ZONE_TEXT_f("\tOrigin: %fx%f", fx_options->gradient.origin[0], fx_options->gradient.origin[1]);
  TRACY_ZONE_TEXT_f(
      "\tRange (WxH, X, Y): %dx%d, %d, %d", fx_options->gradient.range.width, fx_options->gradient.range.height,
      fx_options->gradient.range.x, fx_options->gradient.range.y
  );
  // TODO: Display Colors (not really sure how it works without a scene example...)
  push_fx_debug(renderer);

  fx_draw_set_blending(options->blend_mode);

  struct quad_grad_shader shader = renderer->shaders.quad_grad;
  glUseProgram(shader.program);

  fx_draw_set_projection(shader.proj, pass->projection_matrix, &box);
  glUniform4fv(shader.colors, fx_options->gradient.count, gradient_colors);
  glUniform1i(shader.count, fx_options->gradient.count);
  glUniform2f(shader.size, fx_options->gradient.range.width, fx_options->gradient.range.height);
  glUniform1f(shader.degree, fx_options->gradient.degree);
  glUniform1f(shader.linear, fx_options->gradient.linear);
  glUniform1f(shader.blend, fx_options->gradient.blend);
  glUniform2f(shader.grad_box, fx_options->gradient.range.x, fx_options->gradient.range.y);
  glUniform2f(shader.origin, fx_options->gradient.origin[0], fx_options->gradient.origin[1]);

  fx_draw_quads(&box, options->clip, shader.pos_attrib);
  if (gradient_colors != fx_options->gradient.colors) {
    free(gradient_colors);
  }

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

void fx_render_pass_add_rounded_rect(
    struct fx_gles_render_pass* pass, const struct fx_render_rounded_rect_options* fx_options
) {
  const struct wlr_render_rect_options* options = &fx_options->base;

  struct fx_renderer* renderer = pass->buffer->renderer;

  const struct wlr_render_color converted_color = fx_pass_convert_color(pass, &options->color);
  const struct wlr_render_color* color = &converted_color;
  struct wlr_box box;
  struct wlr_buffer* wlr_buffer = pass->buffer->buffer;
  wlr_render_rect_options_get_box(options, wlr_buffer, &box);

  pixman_region32_t clip_region;
  if (options->clip) {
    pixman_region32_init(&clip_region);
    pixman_region32_copy(&clip_region, options->clip);
  } else {
    pixman_region32_init_rect(&clip_region, box.x, box.y, box.width, box.height);
  }
  const struct wlr_box* clipped_region_box = &fx_options->clipped_region.area;
  const struct fx_corner_fradii* clipped_region_corners = &fx_options->clipped_region.corners;
  fx_draw_clip_region(&clip_region, clipped_region_box, clipped_region_corners, fx_options->clipped_region.inside);
  fx_pass_mark_updated(pass, &box, &clip_region);

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f("Box (WxH, X, Y): %dx%d, %d, %d", box.width, box.height, box.x, box.y);
  TRACY_ZONE_TEXT_f(
      "Clip Box (WxH, X, Y): %dx%d, %d, %d", clipped_region_box->width, clipped_region_box->height,
      clipped_region_box->x, clipped_region_box->y
  );
  TRACY_ZONE_TEXT_f(
      "Clip Box Corners (TL, TR, BL, BR): %f, %f, %f, %f", clipped_region_corners->top_left,
      clipped_region_corners->top_right, clipped_region_corners->bottom_left, clipped_region_corners->bottom_right
  );
  TRACY_ZONE_TEXT_f("Color RGBA: %f, %f, %f, %f", color->r, color->g, color->b, color->a);
  TRACY_ZONE_TEXT_f(
      "Corners (TL, TR, BL, BR): %f, %f, %f, %f", clipped_region_corners->top_left, clipped_region_corners->top_right,
      clipped_region_corners->bottom_left, clipped_region_corners->bottom_right
  );
  push_fx_debug(renderer);

  fx_draw_set_blending(WLR_RENDER_BLEND_MODE_PREMULTIPLIED);

  struct quad_round_shader shader = renderer->shaders.quad_round;

  glUseProgram(shader.program);

  fx_draw_set_projection(shader.proj, pass->projection_matrix, &box);
  glUniform4f(shader.color, color->r, color->g, color->b, color->a);

  glUniform2f(shader.size, box.width, box.height);
  glUniform2f(shader.position, box.x, box.y);
  glUniform2f(shader.clip_size, clipped_region_box->width, clipped_region_box->height);
  glUniform1i(shader.clip_inside, fx_options->clipped_region.inside);
  glUniform2f(shader.clip_position, clipped_region_box->x, clipped_region_box->y);
  uniform_corner_radii_set(&shader.clip_radius, clipped_region_corners);

  struct fx_corner_fradii corners = fx_options->corners;
  uniform_corner_radii_set(&shader.radius, &corners);
  glUniform1i(shader.corner_shape, renderer->corner_shape);

  fx_draw_quads(&box, &clip_region, renderer->shaders.quad_round.pos_attrib);
  pixman_region32_fini(&clip_region);

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

void fx_render_pass_add_border(struct fx_gles_render_pass* pass, const struct fx_render_border_options* options) {
  struct fx_renderer* renderer = pass->buffer->renderer;
  const struct wlr_render_color inner_color = fx_pass_convert_color(pass, &options->inner_color);
  const struct wlr_render_color outer_color = fx_pass_convert_color(pass, &options->outer_color);

  pixman_region32_t clip_region;
  if (options->clip != NULL) {
    pixman_region32_init(&clip_region);
    pixman_region32_copy(&clip_region, options->clip);
  } else {
    pixman_region32_init_rect(&clip_region, options->box.x, options->box.y, options->box.width, options->box.height);
  }
  const bool has_sampling_hole = !wlr_fbox_empty(&options->sampling_hole);
  const struct wlr_fbox hole = has_sampling_hole ? options->sampling_hole
                                                 : (struct wlr_fbox){
                                                       .x = options->clipped_region.area.x,
                                                       .y = options->clipped_region.area.y,
                                                       .width = options->clipped_region.area.width,
                                                       .height = options->clipped_region.area.height,
                                                   };
  struct wlr_box cpu_clip = options->clipped_region.area;
  if (has_sampling_hole) {
    const int left = (int)ceil(hole.x);
    const int top = (int)ceil(hole.y);
    const int right = (int)floor(hole.x + hole.width);
    const int bottom = (int)floor(hole.y + hole.height);
    cpu_clip = (struct wlr_box){
        .x = left,
        .y = top,
        .width = right > left ? right - left : 0,
        .height = bottom > top ? bottom - top : 0,
    };
  }
  // border_color_interior relies on both bars of this cross staying unpainted.
  fx_draw_clip_region(&clip_region, &cpu_clip, &options->clipped_region.corners, false);
  fx_pass_mark_updated(pass, &options->box, &clip_region);

  TRACY_BOTH_ZONES_START(renderer);
  push_fx_debug(renderer);
  fx_draw_set_blending(WLR_RENDER_BLEND_MODE_PREMULTIPLIED);

  struct border_shader shader = renderer->shaders.border;
  glUseProgram(shader.program);
  fx_draw_set_projection(shader.proj, pass->projection_matrix, &options->box);
  glUniform4f(shader.color, outer_color.r, outer_color.g, outer_color.b, outer_color.a);
  glUniform4f(shader.inner_color, inner_color.r, inner_color.g, inner_color.b, inner_color.a);
  glUniform2f(shader.clip_size, hole.width, hole.height);
  glUniform2f(shader.clip_position, hole.x, hole.y);
  uniform_corner_radii_set(&shader.inner_radius, &options->clipped_region.corners);
  uniform_corner_radii_set(&shader.seam_radius, &options->seam_corners);
  uniform_corner_radii_set(&shader.outer_radius, &options->outer_corners);
  glUniform1i(shader.corner_shape, renderer->corner_shape);
  glUniform1f(shader.inner_width, options->inner_width);
  glUniform1f(shader.outer_width, options->outer_width);

  fx_draw_quads(&options->box, &clip_region, shader.pos_attrib);
  pixman_region32_fini(&clip_region);
  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

void fx_render_pass_add_rounded_rect_grad(
    struct fx_gles_render_pass* pass, const struct fx_render_rounded_rect_grad_options* fx_options
) {
  const struct wlr_render_rect_options* options = &fx_options->base;

  struct fx_renderer* renderer = pass->buffer->renderer;

  if (renderer->shaders.quad_grad_round.max_len <= fx_options->gradient.count) {
    glDeleteProgram(renderer->shaders.quad_grad_round.program);
    if (!link_quad_grad_round_program(&renderer->shaders.quad_grad_round, fx_options->gradient.count + 1)) {
      wlr_log(
          WLR_ERROR, "Could not link quad shader after updating max_len to %d. Aborting renderer",
          fx_options->gradient.count + 1
      );
      abort();
    }
  }

  struct wlr_box box;
  struct wlr_buffer* wlr_buffer = pass->buffer->buffer;
  wlr_render_rect_options_get_box(options, wlr_buffer, &box);
  float* gradient_colors = fx_pass_convert_gradient(pass, &fx_options->gradient);
  if (gradient_colors == NULL) {
    return;
  }
  fx_pass_mark_updated(pass, &box, options->clip);

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f("Box (WxH, X, Y): %dx%d, %d, %d", box.width, box.height, box.x, box.y);
  TRACY_ZONE_TEXT_f(
      "Corners (TL, TR, BL, BR): %f, %f, %f, %f", fx_options->corners.top_left, fx_options->corners.top_right,
      fx_options->corners.bottom_left, fx_options->corners.bottom_right
  );
  TRACY_ZONE_TEXT_f("Gradient:");
  TRACY_ZONE_TEXT_f("\tNum Colors: %d", fx_options->gradient.count);
  TRACY_ZONE_TEXT_f("\tBlend: %d", fx_options->gradient.blend);
  TRACY_ZONE_TEXT_f("\tDegree: %f", fx_options->gradient.degree);
  TRACY_ZONE_TEXT_f(
      "\tType: %s",
      fx_options->gradient.linear == 1       ? "Linear"
          : fx_options->gradient.linear == 2 ? "Conic"
                                             : "Unknown"
  );
  TRACY_ZONE_TEXT_f("\tOrigin: %fx%f", fx_options->gradient.origin[0], fx_options->gradient.origin[1]);
  TRACY_ZONE_TEXT_f(
      "\tRange (WxH, X, Y): %dx%d, %d, %d", fx_options->gradient.range.width, fx_options->gradient.range.height,
      fx_options->gradient.range.x, fx_options->gradient.range.y
  );
  // TODO: Display Colors (not really sure how it works without a scene example...)
  push_fx_debug(renderer);

  fx_draw_set_blending(WLR_RENDER_BLEND_MODE_PREMULTIPLIED);

  struct quad_grad_round_shader shader = renderer->shaders.quad_grad_round;
  glUseProgram(shader.program);

  fx_draw_set_projection(shader.proj, pass->projection_matrix, &box);

  glUniform2f(shader.size, box.width, box.height);
  glUniform2f(shader.position, box.x, box.y);

  glUniform4fv(shader.colors, fx_options->gradient.count, gradient_colors);
  glUniform1i(shader.count, fx_options->gradient.count);
  glUniform2f(shader.grad_size, fx_options->gradient.range.width, fx_options->gradient.range.height);
  glUniform1f(shader.degree, fx_options->gradient.degree);
  glUniform1f(shader.linear, fx_options->gradient.linear);
  glUniform1f(shader.blend, fx_options->gradient.blend);
  glUniform2f(shader.grad_box, fx_options->gradient.range.x, fx_options->gradient.range.y);
  glUniform2f(shader.origin, fx_options->gradient.origin[0], fx_options->gradient.origin[1]);

  struct fx_corner_fradii corners = fx_options->corners;
  uniform_corner_radii_set(&shader.radius, &corners);
  glUniform1i(shader.corner_shape, renderer->corner_shape);

  fx_draw_quads(&box, options->clip, shader.pos_attrib);
  if (gradient_colors != fx_options->gradient.colors) {
    free(gradient_colors);
  }

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

void fx_render_pass_add_box_shadow(
    struct fx_gles_render_pass* pass, const struct fx_render_box_shadow_options* options
) {
  struct fx_renderer* renderer = pass->buffer->renderer;

  struct wlr_box box = options->box;
  assert(box.width > 0 && box.height > 0);

  pixman_region32_t clip_region;
  if (options->clip) {
    pixman_region32_init(&clip_region);
    pixman_region32_copy(&clip_region, options->clip);
  } else {
    pixman_region32_init_rect(&clip_region, box.x, box.y, box.width, box.height);
  }
  const struct wlr_box clipped_region_box = options->clipped_region.area;
  struct fx_corner_fradii clipped_region_corners = options->clipped_region.corners;
  const float outset = options->clip_outset;
  const struct wlr_fbox shader_clip = {
      .x = clipped_region_box.x - outset,
      .y = clipped_region_box.y - outset,
      .width = clipped_region_box.width + 2 * outset,
      .height = clipped_region_box.height + 2 * outset,
  };
  // Only discard pixels wholly inside the shader's antialiased cutout.
  struct wlr_box cpu_clip = {
      .x = ceilf(shader_clip.x + 0.5F),
      .y = ceilf(shader_clip.y + 0.5F),
  };
  cpu_clip.width = floorf(shader_clip.x + shader_clip.width - 0.5F) - cpu_clip.x;
  cpu_clip.height = floorf(shader_clip.y + shader_clip.height - 0.5F) - cpu_clip.y;
  if (options->clipped_region.inside) {
    cpu_clip = clipped_region_box;
  }
  if (!wlr_box_empty(&clipped_region_box)) {
    fx_draw_clip_region(&clip_region, &cpu_clip, &clipped_region_corners, options->clipped_region.inside);
  }
  fx_pass_mark_updated(pass, &box, &clip_region);

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f("Box (WxH, X, Y): %dx%d, %d, %d", box.width, box.height, box.x, box.y);
  TRACY_ZONE_TEXT_f(
      "Clip Box (WxH, X, Y): %dx%d, %d, %d", clipped_region_box.width, clipped_region_box.height, clipped_region_box.x,
      clipped_region_box.y
  );
  TRACY_ZONE_TEXT_f(
      "Clip Box Corners (TL, TR, BL, BR): %f, %f, %f, %f", clipped_region_corners.top_left,
      clipped_region_corners.top_right, clipped_region_corners.bottom_left, clipped_region_corners.bottom_right
  );
  TRACY_ZONE_TEXT_f("Shadow Options:");
  TRACY_ZONE_TEXT_f(
      "\tColor RGBA: %f, %f, %f, %f", options->color.r, options->color.g, options->color.b, options->color.a
  );
  TRACY_ZONE_TEXT_f("\tBlur Sigma: %f", options->blur_sigma);
  push_fx_debug(renderer);

  // blending will practically always be needed (unless we have a madman
  // who uses opaque shadows with zero sigma), so just enable it
  fx_draw_set_blending(WLR_RENDER_BLEND_MODE_PREMULTIPLIED);
  // The shader emits straight alpha, so the colour channels scale the source
  // by it, but the alpha channel must land as an ordinary "over": scaling it
  // too leaves 1 - a + a^2 on an opaque destination, and the output transform
  // unpremultiplies by that alpha (dark shadows under a staged mapping).
  glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

  glUseProgram(renderer->shaders.box_shadow.program);

  const struct wlr_render_color converted_color = fx_pass_convert_color(pass, &options->color);
  const struct wlr_render_color* color = &converted_color;
  fx_draw_set_projection(renderer->shaders.box_shadow.proj, pass->projection_matrix, &box);
  glUniform4f(renderer->shaders.box_shadow.color, color->r, color->g, color->b, color->a);
  glUniform1f(renderer->shaders.box_shadow.blur_sigma, options->blur_sigma);
  const bool has_cutout = !wlr_box_empty(&clipped_region_box);
  glUniform2f(
      renderer->shaders.box_shadow.size, has_cutout ? shader_clip.width : box.width - 2 * options->blur_sigma,
      has_cutout ? shader_clip.height : box.height - 2 * options->blur_sigma
  );
  glUniform2f(
      renderer->shaders.box_shadow.position,
      has_cutout ? shader_clip.x + options->offset_x : box.x + options->blur_sigma,
      has_cutout ? shader_clip.y + options->offset_y : box.y + options->blur_sigma
  );
  glUniform1f(renderer->shaders.box_shadow.corner_radius, options->corner_radius);

  uniform_corner_radii_set(&renderer->shaders.box_shadow.clip_radius, &clipped_region_corners);
  glUniform1i(renderer->shaders.box_shadow.corner_shape, renderer->corner_shape);

  glUniform2f(renderer->shaders.box_shadow.clip_position, shader_clip.x, shader_clip.y);
  glUniform2f(renderer->shaders.box_shadow.clip_size, shader_clip.width, shader_clip.height);
  glUniform1i(renderer->shaders.box_shadow.clip_inside, options->clipped_region.inside);

  fx_draw_quads(&box, &clip_region, renderer->shaders.box_shadow.pos_attrib);
  pixman_region32_fini(&clip_region);

  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}
