#include "corner_shape_glsl_src.h"
#include "render/fx_renderer/corner_shape.h"
#include "render/fx_renderer/effect.h"
#include "render/fx_renderer/fx_renderer.h"
#include "render/fx_renderer/pass/capture.h"
#include "render/fx_renderer/pass/color.h"
#include "render/fx_renderer/pass/effect_draw.h"
#include "umbrielfx/render/fx_renderer/fx_offscreen_buffers.h"
#include "umbrielfx/render/pass.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>

// The second pass of a cast shadow: the vertical blur, cut out where the caster draws.
static const char cast_shadow_vertical_src[] =
    "uniform vec2 shadow_step; uniform vec2 shadow_offset;\n"
    "uniform sampler2D shadow_mask; uniform vec2 shadow_mask_size; uniform vec4 shadow_color;\n"
    "uniform vec4 shadow_outline; uniform vec4 shadow_outline_radius;\n"
    "uniform bool shadow_nearest;\n"
    "float shadow_sample(vec2 uv) {\n"
    " if (!shadow_nearest) return umbriel_sample(uv).a;\n"
    " vec2 p = uv * umbriel_size - 0.5; vec2 f = fract(p);\n"
    " vec2 lo = vec2(0.5) / umbriel_size; vec2 hi = vec2(1.0) - lo;\n"
    " vec2 base = (floor(p) + 0.5) / umbriel_size;\n"
    " vec2 step = vec2(1.0) / umbriel_size;\n"
    " float a = umbriel_sample(clamp(base, lo, hi)).a;\n"
    " float b = umbriel_sample(clamp(base + vec2(step.x, 0.0), lo, hi)).a;\n"
    " float c = umbriel_sample(clamp(base + vec2(0.0, step.y), lo, hi)).a;\n"
    " float d = umbriel_sample(clamp(base + step, lo, hi)).a;\n"
    " return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);\n"
    "}\n"
    // How much of the pixel the window's outline leaves uncovered, as box_shadow.frag computes it.
    "float shadow_uncovered(vec2 uv) {\n"
    " vec2 half_size = shadow_outline.zw * 0.5;\n"
    " vec2 p = uv * shadow_mask_size - shadow_outline.xy - half_size;\n"
    " float r = p.y < 0.0 ? (p.x < 0.0 ? shadow_outline_radius.x : shadow_outline_radius.y)\n"
    "                     : (p.x < 0.0 ? shadow_outline_radius.w : shadow_outline_radius.z);\n"
    " return smoothstep(-0.5, 0.5, umbriel_rounded_rect_distance(p, half_size, r));\n"
    "}\n"
    // The caster cuts the shadow out wherever it draws, however translucent: its alpha cannot tell a translucent
    // pixel from a partly covered one, only the outline can. On the outline's antialiased pixels the shadow shows by
    // the missing coverage, unless the caster also draws beyond them (a glow), where the shadow is cut out too.
    // Pinned by umbrielfx/tests/effects.c (cast-shadow-edge).
    "float shadow_hole(vec2 uv) {\n"
    " float hole = 1.0 - smoothstep(0.0, 0.003921569, texture2D(shadow_mask, uv).a);\n"
    " float uncovered = shadow_uncovered(uv);\n"
    " if (hole >= 1.0 || uncovered <= 0.0 || uncovered >= 1.0) return hole;\n"
    " float lowest = 1.0;\n"
    " for (int y = -1; y <= 1; y++) {\n"
    "  for (int x = -1; x <= 1; x++) {\n"
    "   lowest = min(lowest, texture2D(shadow_mask, uv + vec2(float(x), float(y)) / shadow_mask_size).a);\n"
    "  }\n"
    " }\n"
    " return max(hole, uncovered * (1.0 - smoothstep(0.0, 0.003921569, lowest)));\n"
    "}\n"
    "vec4 animation(vec2 uv) {\n"
    " float hole = shadow_hole(uv);\n"
    " if (hole <= 0.0) return vec4(0.0);\n"
    " float a = 0.0; float total = 0.0;\n"
    " for (int i = -8; i <= 8; i++) {\n"
    "  float distance = float(i) / 4.0;\n"
    "  float weight = exp(-0.5 * distance * distance);\n"
    "  a += shadow_sample(clamp(uv - shadow_offset + float(i) * shadow_step,\n"
    "       vec2(0.5) / umbriel_size, vec2(1.0) - vec2(0.5) / umbriel_size)) * weight;\n"
    "  total += weight;\n"
    " } return shadow_color * (a / total) * hole;\n"
    "}\n";

static struct fx_effect_shader* create_cast_shadow_vertical(struct fx_renderer* renderer) {
  char source[sizeof(FX_CORNER_SHAPE_GLSL_DEFINE) + sizeof(corner_shape_glsl_src) + sizeof(cast_shadow_vertical_src)];
  snprintf(
      source, sizeof(source), "%s%s%s", FX_CORNER_SHAPE_GLSL_DEFINE, corner_shape_glsl_src, cast_shadow_vertical_src
  );
  return fx_effect_shader_create(&renderer->wlr_renderer, FX_EFFECT_ANIMATION, source, "internal shadow vertical");
}

bool fx_render_pass_end_animation_shadow(
    struct fx_gles_render_pass* pass, const struct fx_render_cast_shadow_options* options,
    struct wlr_texture** out_caster
) {
  if (out_caster != NULL) {
    *out_caster = NULL;
  }
  struct fx_renderer* renderer = pass->buffer->renderer;
  if (!renderer->animation_shadow_attempted) {
    renderer->animation_shadow_attempted = true;
    // Two bounded separable passes, independent of shadow softness. The
    // analytic shadow also uses sigma = softness / 2 and a finite extent.
    renderer->animation_shadow_horizontal = fx_effect_shader_create(
        &renderer->wlr_renderer, FX_EFFECT_ANIMATION,
        "uniform vec2 shadow_step;\n"
        "vec4 animation(vec2 uv) {\n"
        " float a = 0.0; float total = 0.0;\n"
        " for (int i = -8; i <= 8; i++) {\n"
        "  float distance = float(i) / 4.0;\n"
        "  float weight = exp(-0.5 * distance * distance);\n"
        "  a += umbriel_sample(clamp(uv + float(i) * shadow_step,\n"
        "       vec2(0.5) / umbriel_size, vec2(1.0) - vec2(0.5) / umbriel_size)).a * weight;\n"
        "  total += weight;\n"
        " } return vec4(a / total);\n"
        "}\n",
        "internal shadow horizontal"
    );
    renderer->animation_shadow_vertical = create_cast_shadow_vertical(renderer);
  }
  struct fx_effect_shader* horizontal = renderer->animation_shadow_horizontal;
  struct fx_effect_shader* vertical = renderer->animation_shadow_vertical;
  const float softness = options->softness;
  // The blur pass leases its own scratch buffer, so the caster below it stays in_use while sampled.
  const struct wlr_box caster_box = pass->animation_boxes[pass->animation_depth - 1];
  struct wlr_texture* caster = pass->animation_textures[pass->animation_depth - 1];
  const struct wlr_box full = {.width = caster->width, .height = caster->height};
  // Render the horizontal result on a grid matching the kernel spacing.
  // Linear reconstruction then interpolates between taps instead of leaving
  // visible bands at large softness.
  const float reduction = fmaxf(1.0F, softness / 8.0F);
  const struct wlr_box reduced = {
      .width = (int)ceilf(full.width / reduction),
      .height = (int)ceilf(full.height / reduction),
  };
  if (horizontal == NULL || vertical == NULL || !fx_pass_push_capture(pass, &reduced, false)) {
    wlr_texture_destroy(fx_pass_pop_capture(pass));
    return false;
  }
  const struct fx_animation_parameters params = {0};
  glUseProgram(horizontal->program);
  glUniform2f(glGetUniformLocation(horizontal->program, "shadow_step"), softness / (8.0F * full.width), 0);
  const struct fx_effect_composite horizontal_composite = {
      .shader = horizontal,
      .parameters = &params,
      .logical_box = full,
      .transform = WL_OUTPUT_TRANSFORM_NORMAL,
  };
  const struct fx_effect_draw horizontal_draw = {
      .texture = caster,
      .source_box = full,
      .box = reduced,
      .projection = pass->projection_matrix,
      .blend = true,
      .mark_updated = true,
  };
  fx_effect_draw(pass, &horizontal_composite, &horizontal_draw);
  struct wlr_texture* blurred = fx_pass_pop_capture(pass);
  struct fx_framebuffer* caster_fb = NULL;
  fx_pass_pop_capture_buffer(pass, &caster_fb);
  glUseProgram(vertical->program);
  glUniform1i(
      glGetUniformLocation(vertical->program, "shadow_nearest"),
      pass->has_color_transform && !renderer->exts.half_float_linear
  );
  glUniform2f(glGetUniformLocation(vertical->program, "shadow_step"), 0, softness / (8.0F * full.height));
  glUniform2f(
      glGetUniformLocation(vertical->program, "shadow_offset"), options->offset_x / full.width,
      options->offset_y / full.height
  );
  float premult[4] = {options->color[0], options->color[1], options->color[2], options->color[3]};
  for (unsigned i = 0; i < 3; i++) {
    premult[i] = (pass->has_color_transform ? fx_pass_sdr_to_linear(pass, premult[i]) : premult[i]) * premult[3];
  }
  glUniform4fv(glGetUniformLocation(vertical->program, "shadow_color"), 1, premult);
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, fx_get_texture(caster)->tex);
  glUniform1i(glGetUniformLocation(vertical->program, "shadow_mask"), 1);
  glUniform2f(glGetUniformLocation(vertical->program, "shadow_mask_size"), full.width, full.height);
  const struct clipped_fregion* outline = &options->outline;
  const float outline_outset = options->outline_outset;
  glUniform4f(
      glGetUniformLocation(vertical->program, "shadow_outline"), outline->area.x - caster_box.x - outline_outset,
      outline->area.y - caster_box.y - outline_outset, outline->area.width + 2 * outline_outset,
      outline->area.height + 2 * outline_outset
  );
  glUniform4f(
      glGetUniformLocation(vertical->program, "shadow_outline_radius"), outline->corners.top_left,
      outline->corners.top_right, outline->corners.bottom_right, outline->corners.bottom_left
  );
  glUniform1i(glGetUniformLocation(vertical->program, "umbriel_corner_shape"), renderer->corner_shape);
  const struct fx_effect_composite vertical_composite = {
      .shader = vertical,
      .parameters = &params,
      .logical_box = reduced,
      .transform = WL_OUTPUT_TRANSFORM_NORMAL,
  };
  const struct fx_effect_draw vertical_draw = {
      .texture = blurred,
      .source_box = reduced,
      .box = caster_box,
      .clip = options->clip,
      .projection = pass->projection_matrix,
      .blend = true,
      .mark_updated = true,
  };
  fx_effect_draw(pass, &vertical_composite, &vertical_draw);
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, 0);
  glActiveTexture(GL_TEXTURE0);
  wlr_texture_destroy(blurred);
  if (out_caster != NULL) {
    assert(pass->shadow_caster_fb == NULL);
    pass->shadow_caster_fb = caster_fb;
    *out_caster = caster;
  } else {
    wlr_texture_destroy(caster);
    fx_scratch_release(pass->fx_offscreen_buffers, caster_fb);
  }
  return true;
}

void fx_render_pass_release_shadow_caster(struct fx_gles_render_pass* pass, struct wlr_texture* caster) {
  if (caster != NULL) {
    wlr_texture_destroy(caster);
  }
  if (pass != NULL && pass->shadow_caster_fb != NULL) {
    fx_scratch_release(pass->fx_offscreen_buffers, pass->shadow_caster_fb);
    pass->shadow_caster_fb = NULL;
  }
}
