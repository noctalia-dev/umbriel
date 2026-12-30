// Effect program kinds, generic uniforms, and the composition slots, rendered
// on a headless output. Each case name is a meson test; the executable
// returns 77 without an FP16-capable render node.
#include "types/scene/effects.h"

#include "render/fx_renderer/effect.h"
#include "render_fixture.h"
#include "types/scene/effect_damage.h"
#include "types/scene/live_blur_cache.h"
#include "types/scene/render.h"
#include "types/wlr_scene.h"
#include "umbrielfx/render/effect.h"
#include "umbrielfx/render/pass.h"
#include "umbrielfx/types/scene/background.h"
#include "umbrielfx/types/scene/blur.h"
#include "umbrielfx/types/scene/border.h"
#include "umbrielfx/types/scene/buffer.h"
#include "umbrielfx/types/scene/clip.h"
#include "umbrielfx/types/scene/output.h"
#include "umbrielfx/types/scene/presentation.h"
#include "umbrielfx/types/scene/rect.h"
#include "umbrielfx/types/scene/shadow.h"
#include "umbrielfx/types/scene/update.h"
#include "umbrielfx/types/scene_capture.h"

#include <stdarg.h>
#include <stdlib.h>
#include <wlr/interfaces/wlr_ext_image_capture_source_v1.h>
#include <wlr/util/log.h>
#include <wlr/util/transform.h>

static const char* const kSources[] = {
    [FX_EFFECT_ANIMATION] = "vec4 animation(vec2 uv) { return vec4(uv.x, umbriel_clamped_progress, 0.0, 1.0); }",
    [FX_EFFECT_BORDER] =
        "vec4 border(vec2 uv) { return vec4(umbriel_border_distance(uv) < 0.0 ? 1.0 : 0.0, 0.0, 0.0, 1.0); }",
    [FX_EFFECT_WINDOW] = "vec4 window(vec2 uv) { return umbriel_sample(uv).bgra; }",
    [FX_EFFECT_BACKDROP] = "vec4 backdrop(vec2 uv) { return umbriel_sample(uv); }",
    [FX_EFFECT_SCREEN] = "vec4 screen(vec2 uv) { return umbriel_sample(uv) * 0.5; }",
    [FX_EFFECT_CURSOR] = "vec4 cursor(vec2 uv) { return vec4(umbriel_pointer, 0.0, 1.0); }",
};

static bool test_kinds(struct fixture* fixture) {
  bool ok = true;
  for (int kind = FX_EFFECT_ANIMATION; kind <= FX_EFFECT_CURSOR; kind++) {
    struct fx_effect_shader* shader = fx_effect_shader_create(fixture->renderer, kind, kSources[kind], "kinds");
    ok &= check(shader != NULL, "every kind compiles its own entry point");
    ok &= check(shader == NULL || fx_effect_shader_kind(shader) == (enum fx_effect_kind)kind, "kind is retained");
    fx_effect_shader_unref(shader);
  }
  // A source for the wrong kind has no entry point and must be rejected, not silently accepted.
  struct fx_effect_shader* wrong =
      fx_effect_shader_create(fixture->renderer, FX_EFFECT_BORDER, kSources[FX_EFFECT_ANIMATION], "wrong-kind");
  ok &= check(wrong == NULL, "a border program without vec4 border(vec2) is rejected");
  fx_effect_shader_unref(wrong);
  return ok;
}

static bool test_reads(struct fixture* fixture) {
  struct fx_effect_shader* timed = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW,
      "vec4 window(vec2 uv) { return umbriel_sample(uv) * (0.5 + 0.5 * sin(umbriel_time)); }", "reads-time"
  );
  struct fx_effect_shader* still = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, "vec4 window(vec2 uv) { return umbriel_sample(uv); }", "reads-none"
  );
  bool ok = check(timed != NULL && still != NULL, "both window programs compile");
  if (ok) {
    ok &= check(fx_effect_shader_reads(timed, "umbriel_time"), "umbriel_time is an active uniform");
    ok &= check(!fx_effect_shader_reads(still, "umbriel_time"), "an unused umbriel_time is eliminated");
    ok &= check(!fx_effect_shader_reads(still, "no_such_uniform"), "unknown names are not read");
  }
  fx_effect_shader_unref(timed);
  fx_effect_shader_unref(still);
  return ok;
}

// Renders `shader` over a 16x16 capture of a solid magenta rect and returns the
// centre pixel through `out` (B, G, R, A).
static bool render_animation(
    struct fixture* fixture, struct fx_effect_shader* shader, const struct fx_animation_parameters* parameters,
    int expand, uint8_t out[4]
) {
  struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, TEST_WIDTH, TEST_HEIGHT);
  if (!check(target != NULL, "target buffer")) {
    return false;
  }
  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(fixture->renderer, target, NULL);
  if (!check(pass != NULL, "pass")) {
    wlr_buffer_drop(target);
    return false;
  }
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(pass);
  bool ok = check(fx_render_pass_init_offscreen_buffers(pass, fixture->output), "offscreen buffers");
  ok &= check(fx_render_pass_begin_animation(fx_pass), "capture begins");
  const struct wlr_box box = {.x = 4, .y = 4, .width = 8, .height = 8};
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = box, .color = {.r = 1, .g = 0, .b = 1, .a = 1}, .blend_mode = WLR_RENDER_BLEND_MODE_NONE
      }
  );
  const struct fx_effect_composite composite = {
      .shader = shader,
      .parameters = parameters,
      .box = box,
      .logical_box = box,
      .transform = WL_OUTPUT_TRANSFORM_NORMAL,
      .expand = expand,
  };
  fx_render_pass_end_effect(fx_pass, &composite);
  ok &= check(wlr_render_pass_submit(pass), "submit");
  ok &= fixture_read_pixel(fixture, target, 8, 8, out);
  wlr_buffer_drop(target);
  return ok;
}

// Long-running effects feed large angles into the GPU's native trigonometry.
// On Intel these can stop following the angle or collapse a rotation entirely.
// Check rendered values against CPU math, including every GLSL overload and
// negative angles, without depending on a particular cursor's artwork.
static bool test_long_running_trig(struct fixture* fixture) {
  static const char* const sources[] = {
      "const float zero = sin(0.0); const float one = cos(0.0);\n"
      "vec4 animation(vec2 uv) { float a = umbriel_time * 1.8 + zero; "
      "return vec4(0.5 + 0.5 * vec3(sin(a), cos(a), sin(-a)), one); }",
      "vec4 animation(vec2 uv) { float a = umbriel_time * 1.8; "
      "vec2 s = sin(vec2(a, -a)); vec2 c = cos(vec2(a, -a)); "
      "return vec4(0.5 + 0.5 * vec3(s.x, c.y, s.y), 1.0); }",
      "vec4 animation(vec2 uv) { float a = umbriel_time * 1.8; "
      "vec3 s = sin(vec3(a, a + 1.0, -a)); vec3 c = cos(vec3(-a, a, a + 1.0)); "
      "return vec4(0.5 + 0.5 * vec3(s.x, c.y, s.z), 1.0); }",
      "vec4 animation(vec2 uv) { float a = umbriel_time * 1.8; "
      "vec4 s = sin(vec4(a + 1.0, a, a + 2.0, -a)); vec4 c = cos(vec4(a + 1.0, -a, a, a + 2.0)); "
      "return vec4(0.5 + 0.5 * vec3(s.y, c.z, s.w), 1.0); }",
  };
  static const float times[] = {0.0f, 1.0f, -1.0f, 63320.0f, 63320.125f, 63320.25f, -63320.0f, 100000.0f};
  bool ok = true;
  for (unsigned kind = 0; kind < sizeof(sources) / sizeof(sources[0]); kind++) {
    struct fx_effect_shader* shader =
        fx_effect_shader_create(fixture->renderer, FX_EFFECT_ANIMATION, sources[kind], "long-running-trig");
    if (!check(shader != NULL, "trigonometry overload compiles")) {
      return false;
    }
    struct fx_animation_parameters parameters = {0};
    struct fx_uniform* time = fx_parameters_add_uniform(&parameters, "umbriel_time", FX_UNIFORM_FLOAT, 1);
    for (unsigned i = 0; i < sizeof(times) / sizeof(times[0]); i++) {
      time->floats[0] = times[i];
      uint8_t pixel[4];
      if (!render_animation(fixture, shader, &parameters, 0, pixel)) {
        ok = false;
        break;
      }
      const float angle = times[i] * 1.8f;
      const float expected[] = {sinf(-angle), cosf(angle), sinf(angle)}; // B, G, R
      for (unsigned channel = 0; channel < 3; channel++) {
        const float encoded = 127.5f * (1.0f + expected[channel]);
        if (fabsf(pixel[channel] - encoded) > 3.0f) {
          fprintf(
              stderr, "FAIL: trig overload %u time %.3f channel %u: got %u, expected %.2f\n", kind, times[i], channel,
              pixel[channel], encoded
          );
          ok = false;
        }
      }
    }
    fx_effect_shader_unref(shader);
  }
  return ok;
}

static int clamp_logs;

// Counts the binder's oversized-count message for `pal` on the oversized-count program.
static void count_clamp_logs(enum wlr_log_importance importance, const char* fmt, va_list args) {
  char message[512];
  vsnprintf(message, sizeof(message), fmt, args);
  if (strstr(message, "oversized-count") != NULL && strstr(message, "'pal'") != NULL) {
    clamp_logs++;
  }
  if (importance == WLR_ERROR) {
    fprintf(stderr, "%s\n", message);
  }
}

static int failure_logs;
static const char* failure_log_needle;

// Counts messages containing `failure_log_needle`.
static void count_failure_logs(enum wlr_log_importance importance, const char* fmt, va_list args) {
  char message[512];
  vsnprintf(message, sizeof(message), fmt, args);
  if (strstr(message, failure_log_needle) != NULL) {
    failure_logs++;
  }
}

static bool test_uniforms(struct fixture* fixture) {
  struct fx_effect_shader* shader = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION,
      "uniform float gain; uniform vec3 tint; uniform int steps;\n"
      "vec4 animation(vec2 uv) { return vec4(tint * gain * float(steps), 1.0); }",
      "uniforms"
  );
  if (!check(shader != NULL, "uniform program compiles")) {
    return false;
  }
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  struct fx_uniform* gain = fx_parameters_add_uniform(&parameters, "gain", FX_UNIFORM_FLOAT, 1);
  struct fx_uniform* tint = fx_parameters_add_uniform(&parameters, "tint", FX_UNIFORM_VEC3, 1);
  struct fx_uniform* steps = fx_parameters_add_uniform(&parameters, "steps", FX_UNIFORM_INT, 1);
  bool ok = check(gain != NULL && tint != NULL && steps != NULL, "three uniforms fit");
  gain->floats[0] = 0.5f;
  tint->floats[0] = 1.0f;
  tint->floats[1] = 0.0f;
  tint->floats[2] = 0.0f;
  steps->ints[0] = 2;
  uint8_t pixel[4];
  ok &= render_animation(fixture, shader, &parameters, 0, pixel)
      && check(pixel[2] > 250 && pixel[1] < 5 && pixel[0] < 5, "float, vec3 and int uniforms bind by name");

  // A type mismatch is skipped: the uniform keeps its previous value on this
  // program, so `gain` stays 0.5 from the draw above and only `tint` changes.
  struct fx_animation_parameters mismatch = parameters;
  mismatch.uniforms[0].type = FX_UNIFORM_INT; // gain declared float
  mismatch.uniforms[0].ints[0] = 9;
  mismatch.uniforms[1].floats[0] = 0.0f;
  mismatch.uniforms[1].floats[2] = 1.0f; // blue tint
  ok &= render_animation(fixture, shader, &mismatch, 0, pixel)
      && check(pixel[0] > 250 && pixel[2] < 5, "a mismatched uniform is skipped while the others still bind");

  // Unknown names are ignored without failing the draw.
  struct fx_animation_parameters unknown = parameters;
  fx_parameters_add_uniform(&unknown, "missing", FX_UNIFORM_FLOAT, 1);
  ok &= render_animation(fixture, shader, &unknown, 0, pixel)
      && check(pixel[2] > 250, "an unknown uniform name is ignored");
  fx_effect_shader_unref(shader);

  // The palette preamble: umbriel_palette_at wraps over the supplied entries and is transparent black without any.
  struct fx_effect_shader* palette = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION, "vec4 animation(vec2 uv) { return umbriel_palette_at(1.25); }", "palette"
  );
  ok &= check(palette != NULL, "palette program compiles");
  struct fx_animation_parameters colours = {.progress = 1, .linear_progress = 1, .direction = 1};
  struct fx_uniform* entries = fx_parameters_add_uniform(&colours, "umbriel_palette", FX_UNIFORM_VEC4, 4);
  struct fx_uniform* count = fx_parameters_add_uniform(&colours, "umbriel_palette_count", FX_UNIFORM_INT, 1);
  ok &= check(entries != NULL && count != NULL, "palette uniforms fit");
  const float table[16] = {1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1, 1, 1, 0, 1};
  memcpy(entries->floats, table, sizeof(table));
  count->ints[0] = 4;
  // t = 1.25 wraps to 0.25 -> entry 1 (green).
  ok &= render_animation(fixture, palette, &colours, 0, pixel)
      && check(pixel[1] > 250 && pixel[2] < 5, "umbriel_palette_at wraps into the palette");
  struct fx_animation_parameters none = {.progress = 1, .linear_progress = 1, .direction = 1};
  ok &= render_animation(fixture, palette, &none, 0, pixel)
      && check(pixel[3] < 5, "without a palette the lookup is transparent black");
  fx_effect_shader_unref(palette);

  // A count above the program's active array size binds the active elements and is logged once per program and name.
  struct fx_effect_shader* oversized = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION,
      "uniform vec4 pal[2];\nvec4 animation(vec2 uv) { return vec4(pal[0].r, 0.0, pal[1].b, 1.0); }", "oversized-count"
  );
  ok &= check(oversized != NULL, "oversized-count program compiles");
  struct fx_animation_parameters exact = {.progress = 1, .linear_progress = 1, .direction = 1};
  struct fx_uniform* pal_exact = fx_parameters_add_uniform(&exact, "pal", FX_UNIFORM_VEC4, 2);
  ok &= check(pal_exact != NULL, "a count matching the declared array size fits");
  if (pal_exact != NULL) {
    pal_exact->floats[0] = 1.0f;
    pal_exact->floats[3] = 1.0f; // red
  }
  ok &= render_animation(fixture, oversized, &exact, 0, pixel)
      && check(pixel[2] > 250 && pixel[0] < 5, "pal[0] and pal[1] bind when count matches the declared array size");
  struct fx_animation_parameters over = {.progress = 1, .linear_progress = 1, .direction = 1};
  struct fx_uniform* pal_over = fx_parameters_add_uniform(&over, "pal", FX_UNIFORM_VEC4, 4);
  ok &= check(pal_over != NULL, "a count larger than the declared array size still fits fx_uniform storage");
  if (pal_over != NULL) {
    const float values[16] = {1, 0, 0, 1, 0, 0, 1, 1, 0, 1, 0, 1, 0, 1, 0, 1}; // red, blue, green, green
    memcpy(pal_over->floats, values, sizeof(values));
  }
  clamp_logs = 0;
  wlr_log_init(WLR_DEBUG, count_clamp_logs);
  ok &= render_animation(fixture, oversized, &over, 0, pixel)
      && check(
            pixel[2] > 250 && pixel[0] > 250 && pixel[1] < 5,
            "an oversized count binds pal[0] and pal[1] from its first two values"
      );
  ok &= render_animation(fixture, oversized, &over, 0, pixel);
  wlr_log_init(WLR_ERROR, NULL);
  ok &= check(clamp_logs == 1, "an oversized count is logged once per program and name");
  fx_effect_shader_unref(oversized);

  // A constant index folds the reads to pal[0], so drivers may report an active size of 1 for a declared pal[2].
  struct fx_effect_shader* folded = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION, "uniform vec4 pal[2];\nvec4 animation(vec2 uv) { return pal[0]; }",
      "folded-count"
  );
  ok &= check(folded != NULL, "folded-count program compiles");
  struct fx_animation_parameters pair = {.progress = 1, .linear_progress = 1, .direction = 1};
  struct fx_uniform* pal_pair = fx_parameters_add_uniform(&pair, "pal", FX_UNIFORM_VEC4, 2);
  ok &= check(pal_pair != NULL, "a two-element palette fits");
  if (pal_pair != NULL) {
    pal_pair->floats[1] = 1.0f;
    pal_pair->floats[3] = 1.0f; // green
    pal_pair->floats[4] = 1.0f;
    pal_pair->floats[7] = 1.0f; // red
  }
  ok &= render_animation(fixture, folded, &pair, 0, pixel)
      && check(pixel[1] > 250 && pixel[2] < 5, "count 2 binds pal[0] when only pal[0] is read");
  fx_effect_shader_unref(folded);

  // A name too long for the cache is skipped, never cached as a truncated alias of a real uniform.
  struct fx_effect_shader* long_name = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION,
      "uniform vec4 abcdefghijklmnopqrstuvwxyz0123456789ABCD;\n"
      "uniform float abcdefghijklmnopqrstuvwxyz01234;\n"
      "vec4 animation(vec2 uv) {\n"
      "  return vec4(abcdefghijklmnopqrstuvwxyz01234, 0.0, 0.0, 1.0) + abcdefghijklmnopqrstuvwxyz0123456789ABCD;\n"
      "}",
      "long-name"
  );
  ok &= check(long_name != NULL, "long-uniform-name program compiles");
  ok &= check(
      !fx_effect_shader_reads(long_name, "abcdefghijklmnopqrstuvwxyz0123456789ABCD"),
      "a 40-character uniform name is not cached under a truncated alias"
  );
  ok &= check(
      fx_effect_shader_reads(long_name, "abcdefghijklmnopqrstuvwxyz01234"),
      "the real 31-character uniform sharing that prefix is still cached under its own name"
  );
  unsigned name_matches = 0;
  for (unsigned i = 0; i < long_name->uniform_count; i++) {
    if (strcmp(long_name->uniforms[i].name, "abcdefghijklmnopqrstuvwxyz01234") == 0) {
      name_matches++;
      ok &= check(
          long_name->uniforms[i].type == GL_FLOAT,
          "the cached entry for the 31-character name keeps its declared float type"
      );
    }
  }
  ok &= check(
      name_matches == 1, "the 31-character name is cached exactly once, not aliased by the truncated 40-character name"
  );
  struct fx_animation_parameters named = {.progress = 1, .linear_progress = 1, .direction = 1};
  struct fx_uniform* short_uniform =
      fx_parameters_add_uniform(&named, "abcdefghijklmnopqrstuvwxyz01234", FX_UNIFORM_FLOAT, 1);
  ok &= check(short_uniform != NULL, "the 31-character name fits fx_uniform storage");
  if (short_uniform != NULL) {
    short_uniform->floats[0] = 1.0f;
  }
  ok &= render_animation(fixture, long_name, &named, 0, pixel)
      && check(
            pixel[2] > 250 && pixel[3] > 250,
            "binding the real short uniform by name is not blocked by the skipped long alias"
      );
  fx_effect_shader_unref(long_name);

  // Hand-built entries whose count exceeds their own storage are rejected, leaving the previous binding.
  struct fx_effect_shader* bounded = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION,
      "uniform int steps[8]; uniform vec4 tints[9];\n"
      "vec4 animation(vec2 uv) { return vec4(tints[0].rgb * float(steps[0]), 1.0); }",
      "bounded-count"
  );
  ok &= check(bounded != NULL, "bounded-count program compiles");
  struct fx_animation_parameters fitting = {.progress = 1, .linear_progress = 1, .direction = 1};
  struct fx_uniform* fitting_steps = fx_parameters_add_uniform(&fitting, "steps", FX_UNIFORM_INT, 1);
  struct fx_uniform* fitting_tints = fx_parameters_add_uniform(&fitting, "tints", FX_UNIFORM_VEC4, 1);
  ok &= check(fitting_steps != NULL && fitting_tints != NULL, "fitting entries fit");
  if (fitting_steps != NULL && fitting_tints != NULL) {
    fitting_steps->ints[0] = 1;
    fitting_tints->floats[0] = 1.0f;
    fitting_tints->floats[3] = 1.0f; // red
  }
  ok &= render_animation(fixture, bounded, &fitting, 0, pixel)
      && check(pixel[2] > 250 && pixel[1] < 5, "fitting int and vec4 array entries bind");
  struct fx_animation_parameters too_many_ints = fitting;
  too_many_ints.uniforms[0].count = 5; // ints[] holds 4
  too_many_ints.uniforms[0].ints[0] = 0;
  ok &= render_animation(fixture, bounded, &too_many_ints, 0, pixel)
      && check(pixel[2] > 250, "an INT entry with count > 4 is rejected");
  struct fx_animation_parameters too_many_floats = fitting;
  too_many_floats.uniforms[1].count = 9; // 36 floats; floats[] holds 32
  too_many_floats.uniforms[1].floats[0] = 0.0f;
  too_many_floats.uniforms[1].floats[1] = 1.0f; // green
  ok &= render_animation(fixture, bounded, &too_many_floats, 0, pixel)
      && check(pixel[2] > 250 && pixel[1] < 5, "a float entry past FX_UNIFORM_FLOATS_MAX is rejected");
  // Dedicated arrays share the same checks without enlarging every fx_uniform.
  struct wlr_egl_context previous;
  struct fx_renderer* renderer = fx_get_renderer(fixture->renderer);
  if (check(wlr_egl_make_current(renderer->egl, &previous), "external uniform context")) {
    float values[9][4] = {{0.0f, 1.0f, 0.0f, 1.0f}};
    float actual[4] = {0};
    glUseProgram(bounded->program);
    fx_effect_shader_bind_uniform_data(bounded, "tints", FX_UNIFORM_VEC4, 9, values, sizeof(values));
    glGetUniformfv(bounded->program, glGetUniformLocation(bounded->program, "tints[0]"), actual);
    ok &= check(
        actual[1] == 1.0f && actual[0] == 0.0f,
        "external array larger than inline storage binds and clamps to active size"
    );
    values[0][0] = 1.0f;
    values[0][1] = 0.0f;
    fx_effect_shader_bind_uniform_data(
        bounded, "tints", FX_UNIFORM_VEC4, 9, values, sizeof(values) - sizeof(values[0])
    );
    fx_effect_shader_bind_uniform_data(bounded, "tints", FX_UNIFORM_VEC4, 1, NULL, sizeof(values));
    fx_effect_shader_bind_uniform_data(bounded, "tints", FX_UNIFORM_VEC3, 1, values, sizeof(values));
    glGetUniformfv(bounded->program, glGetUniformLocation(bounded->program, "tints[0]"), actual);
    ok &= check(
        actual[1] == 1.0f && actual[0] == 0.0f,
        "short storage, null data and wrong external types preserve the previous binding"
    );
    wlr_egl_restore_context(&previous);
  } else {
    ok = false;
  }
  fx_effect_shader_unref(bounded);
  return ok;
}

// Clears `target`, captures a green rect over `box` (buffer coordinates), and
// composites `shader` over it with `expand`.
static bool render_expand(
    struct fixture* fixture, struct wlr_buffer* target, struct fx_effect_shader* shader, const struct wlr_box* box,
    const struct wlr_box* logical_box, enum wl_output_transform transform, int expand
) {
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(fixture->renderer, target, NULL);
  if (!check(pass != NULL, "pass")) {
    return false;
  }
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(pass);
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = {.width = TEST_WIDTH, .height = TEST_HEIGHT}, .color = {0}, .blend_mode = WLR_RENDER_BLEND_MODE_NONE
      }
  );
  bool ok = check(fx_render_pass_init_offscreen_buffers(pass, fixture->output), "offscreen buffers");
  ok &= check(fx_render_pass_begin_animation(fx_pass), "capture begins");
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = *box, .color = {.r = 0, .g = 1, .b = 0, .a = 1}, .blend_mode = WLR_RENDER_BLEND_MODE_NONE
      }
  );
  const struct fx_effect_composite composite = {
      .shader = shader,
      .parameters = &parameters,
      .box = *box,
      .logical_box = *logical_box,
      .transform = transform,
      .expand = expand,
  };
  fx_render_pass_end_effect(fx_pass, &composite);
  ok &= check(wlr_render_pass_submit(pass), "submit");
  return ok;
}

static bool painted(struct fixture* fixture, struct wlr_buffer* target, int x, int y) {
  uint8_t pixel[4];
  return fixture_read_pixel(fixture, target, x, y, pixel) && pixel[2] > 250 && pixel[3] > 250;
}

static bool blank(struct fixture* fixture, struct wlr_buffer* target, int x, int y) {
  uint8_t pixel[4];
  return fixture_read_pixel(fixture, target, x, y, pixel) && pixel[2] < 5 && pixel[3] < 5;
}

static bool test_expand(struct fixture* fixture) {
  // Solid red everywhere the program is drawn: with expand, red must reach past the node box.
  struct fx_effect_shader* shader = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION,
      "vec4 animation(vec2 uv) { return vec4(1.0, 0.0, 0.0, 1.0) * umbriel_expand.x * 4.0 + umbriel_sample(uv) * 0.0; "
      "}",
      "expand"
  );
  struct fx_effect_shader* scaled = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION,
      "vec4 animation(vec2 uv) { return vec4(umbriel_scale, 0.0, 0.0, 1.0) + umbriel_sample(uv) * 0.0; }",
      "expand-scale"
  );
  struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, TEST_WIDTH, TEST_HEIGHT);
  if (!check(shader != NULL && scaled != NULL && target != NULL, "expand programs compile and the target exists")) {
    fx_effect_shader_unref(shader);
    fx_effect_shader_unref(scaled);
    wlr_buffer_drop(target);
    return false;
  }
  // expand = 2 logical px on an unscaled target: the drawn box is 8x8 at (4,4), so umbriel_expand.x == 0.25.
  const struct wlr_box box = {.x = 6, .y = 6, .width = 4, .height = 4};
  bool ok = render_expand(fixture, target, shader, &box, &box, WL_OUTPUT_TRANSFORM_NORMAL, 2);
  ok &= check(
      painted(fixture, target, 8, 8) && painted(fixture, target, 4, 4),
      "the program paints the node box and its expand margin"
  );
  ok &= check(blank(fixture, target, 2, 2), "nothing is drawn past the expanded box");

  // An 8x4 node at (4,6) on a 90-degree output: its buffer box is 4x8, and the
  // 2 px margin holds on both buffer axes with umbriel_scale == 1.
  const struct wlr_box logical = {.x = 4, .y = 6, .width = 8, .height = 4};
  struct wlr_box rotated;
  wlr_box_transform(&rotated, &logical, wlr_output_transform_invert(WL_OUTPUT_TRANSFORM_90), TEST_WIDTH, TEST_HEIGHT);
  ok &= render_expand(fixture, target, scaled, &rotated, &logical, WL_OUTPUT_TRANSFORM_90, 2);
  const int left = rotated.x - 2, right = rotated.x + rotated.width + 1;
  const int top = rotated.y - 2, bottom = rotated.y + rotated.height + 1;
  const int mid_x = rotated.x + rotated.width / 2, mid_y = rotated.y + rotated.height / 2;
  ok &= check(painted(fixture, target, mid_x, mid_y), "the rotated node box is painted with umbriel_scale 1");
  ok &= check(
      painted(fixture, target, left, mid_y) && painted(fixture, target, right, mid_y),
      "the rotated margin covers 2 px on the buffer x axis"
  );
  ok &= check(
      painted(fixture, target, mid_x, top) && painted(fixture, target, mid_x, bottom),
      "the rotated margin covers 2 px on the buffer y axis"
  );
  ok &= check(
      blank(fixture, target, left - 1, mid_y)
          && blank(fixture, target, right + 1, mid_y)
          && blank(fixture, target, mid_x, top - 1)
          && blank(fixture, target, mid_x, bottom + 1),
      "nothing is drawn past the rotated expanded box"
  );
  wlr_buffer_drop(target);
  fx_effect_shader_unref(shader);
  fx_effect_shader_unref(scaled);
  return ok;
}

static bool test_renderer_destroy(struct fixture* fixture) {
  int fd = fcntl(fixture->drm_fd, F_DUPFD_CLOEXEC, 0);
  struct wlr_renderer* renderer = fx_renderer_create_with_drm_fd(fd);
  if (!check(renderer != NULL, "second renderer")) {
    close(fd);
    return false;
  }
  struct fx_effect_shader* shader =
      fx_effect_shader_create(renderer, FX_EFFECT_WINDOW, kSources[FX_EFFECT_WINDOW], "destroy");
  bool ok = check(shader != NULL, "program on the second renderer");
  wlr_renderer_destroy(renderer);
  // The scene may still hold references after the context is gone; unref must not touch GL names.
  fx_effect_shader_unref(shader);
  return ok;
}

// A persistent slot on one node must not disturb an unrelated node's culling
// and must draw only inside its own bounds. Layout (16x16 output):
//   background: opaque blue rect covering everything
//   effect node: opaque rect 4x4 at (2,2) with a persistent (window slot) program returning green
//   bystander: opaque red rect 4x4 at (10,10), no effect
static bool test_persistent_scene(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float blue[4] = {0, 0, 1, 1}, red[4] = {1, 0, 0, 1}, white[4] = {1, 1, 1, 1};
  struct wlr_scene_rect* background = wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
  struct wlr_scene_rect* effect = wlr_scene_rect_create(&scene->tree, 4, 4, white);
  wlr_scene_node_set_position(&effect->node, 2, 2);
  struct wlr_scene_rect* bystander = wlr_scene_rect_create(&scene->tree, 4, 4, red);
  wlr_scene_node_set_position(&bystander->node, 10, 10);
  struct fx_effect_shader* green = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, "vec4 window(vec2 uv) { return vec4(0.0, 1.0, 0.0, 1.0); }",
      "persistent-scene"
  );
  bool ok = check(green != NULL, "window program compiles");
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  wlr_scene_node_set_animation(&effect->node, FX_SLOT_WINDOW, green, &parameters);
  struct fx_effect_requirements requirements = wlr_scene_node_effect_requirements(&scene->tree.node);
  ok &= check(
      requirements.persistent && requirements.in_place && !requirements.light,
      "subtree requirements include the bound window program"
  );
  // Only the effect's own subtree stops culling: the bystander still hides
  // the background beneath it.
  ok &= check(
      pixman_region32_contains_point(&background->node.visible, 3, 3, NULL),
      "the background stays visible under the effect node"
  );
  ok &= check(
      !pixman_region32_contains_point(&background->node.visible, 12, 12, NULL),
      "the bystander still culls the background"
  );

  struct wlr_output_state state;
  fx_renderer_fail_animation_capture_for_test(fixture->renderer, true);
  struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
  fx_renderer_fail_animation_capture_for_test(fixture->renderer, false);
  ok &= check(rendered != NULL, "scene renders with a persistent slot");
  if (rendered != NULL) {
    uint8_t at_effect[4], at_bystander[4], at_background[4];
    const bool pixels_read = fixture_read_pixel(fixture, rendered, 3, 3, at_effect)
        && fixture_read_pixel(fixture, rendered, 12, 12, at_bystander)
        && fixture_read_pixel(fixture, rendered, 8, 2, at_background);
    ok &= pixels_read;
    if (pixels_read) {
      ok &= check(at_effect[1] > 250 && at_effect[2] < 5, "the persistent program paints its node");
      ok &= check(at_bystander[2] > 250 && at_bystander[1] < 5, "an unrelated node is untouched");
      ok &= check(at_background[0] > 250, "the background outside the node is untouched");
    }
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  struct fx_offscreen_buffers* captured = fx_offscreen_buffers_try_get(fixture->output);
  ok &= check(
      captured != NULL && captured->scratch.count == 1, "the in-place window slot copies its target without a capture"
  );

  // With the slot removed nothing keeps the scene's effect list: the next
  // render must not re-add offscreen buffers. Existing scratch, the last
  // working set, is released after its idle limit.
  wlr_scene_node_set_animation(&effect->node, FX_SLOT_WINDOW, NULL, NULL);
  requirements = wlr_scene_node_effect_requirements(&scene->tree.node);
  ok &= check(
      !requirements.persistent && !requirements.in_place && !requirements.light,
      "removing the final bound program clears subtree requirements"
  );
  struct wlr_output_state again;
  struct wlr_buffer* plain = fixture_render_scene(fixture, scene_output, &again);
  ok &= check(plain != NULL, "scene renders after the slot is removed");
  if (plain != NULL) {
    wlr_buffer_unlock(plain);
  }
  wlr_output_state_finish(&again);
  struct wlr_output_state again2;
  struct wlr_buffer* plain2 = fixture_render_scene(fixture, scene_output, &again2);
  ok &= check(plain2 != NULL, "second idle frame renders after the slot is removed");
  if (plain2 != NULL) {
    wlr_buffer_unlock(plain2);
  }
  wlr_output_state_finish(&again2);
  for (int i = 2; i <= FX_SCRATCH_WORKING_SET_IDLE_FRAME_LIMIT; i++) {
    struct wlr_output_state idle;
    struct wlr_buffer* buffer = fixture_render_scene(fixture, scene_output, &idle);
    ok &= check(buffer != NULL, "retained scratch retirement frame renders");
    if (buffer != NULL) {
      wlr_buffer_unlock(buffer);
    }
    wlr_output_state_finish(&idle);
  }
  struct fx_offscreen_buffers* fbos = fx_offscreen_buffers_try_get(fixture->output);
  ok &= check(fbos == NULL || fbos->scratch.count == 0, "effect buffers are released without effects");

  // Scene teardown finishes the root's effect state before the nodes that
  // still carry slots.
  wlr_scene_node_set_animation(&effect->node, FX_SLOT_WINDOW, green, &parameters);
  fx_effect_shader_unref(green);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// A topmost opaque full-output buffer may scan out even when stale occluded
// backdrop/blur entries remain in the render list below it.
static bool test_direct_scanout_occluded(struct fixture* fixture) {
  bool ok = true;
  struct wlr_output_state enable;
  wlr_output_state_init(&enable);
  wlr_output_state_set_enabled(&enable, true);
  wlr_output_state_set_custom_mode(&enable, TEST_WIDTH, TEST_HEIGHT, 0);
  ok &= check(wlr_output_commit_state(fixture->output, &enable), "enable direct scanout output");
  wlr_output_state_finish(&enable);

  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = scene != NULL ? wlr_scene_output_create(scene, fixture->output) : NULL;
  if (!check(scene != NULL && output != NULL, "create direct scanout scene")) {
    if (scene != NULL) {
      wlr_scene_node_destroy(&scene->tree.node);
    }
    return false;
  }

  const float blue[4] = {0, 0, 1, 1};
  struct wlr_scene_rect* backdrop = wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
  struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_buffer* source = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_scene_buffer* top = source != NULL ? wlr_scene_buffer_create(&scene->tree, source) : NULL;
  if (source != NULL) {
    wlr_buffer_drop(source);
  }
  if (!check(backdrop != NULL && blur != NULL && top != NULL, "create backdrop, blur, and fullscreen buffer")) {
    wlr_scene_node_destroy(&scene->tree.node);
    return false;
  }

  pixman_region32_t full;
  pixman_region32_init_rect(&full, 0, 0, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_buffer_set_opaque_region(top, &full);
  // Preserve the stale visibility the incremental scene update leaves behind
  // while live blur or overview effects keep occluded nodes listed.
  pixman_region32_copy(&backdrop->node.visible, &full);
  pixman_region32_copy(&blur->node.visible, &full);
  pixman_region32_copy(&top->node.visible, &full);

  struct wlr_output_state state;
  wlr_output_state_init(&state);
  ok &= check(wlr_scene_output_build_state(output, &state, NULL), "build opaque direct scanout frame");
  struct render_list_entry* entries = output->render_list.data;
  const int entry_count = output->render_list.size / sizeof(*entries);
  ok &= check(
      entry_count > 1 && entries[0].node == &top->node, "stale lower entries remain listed below the fullscreen buffer"
  );
  ok &= check(
      wlr_scene_output_direct_scanout_status(output) == WLR_SCENE_DIRECT_SCANOUT_ACTIVE,
      "an opaque full-output buffer scans out past occluded blur entries"
  );
  ok &= check(wlr_scene_output_direct_scanout_buffer(output) == top, "the topmost fullscreen buffer is scanned out");
  wlr_output_state_finish(&state);

  pixman_region32_t empty;
  pixman_region32_init(&empty);
  wlr_scene_buffer_set_opaque_region(top, &empty);
  pixman_region32_fini(&empty);
  pixman_region32_copy(&backdrop->node.visible, &full);
  pixman_region32_copy(&blur->node.visible, &full);
  pixman_region32_copy(&top->node.visible, &full);

  wlr_output_state_init(&state);
  ok &= check(wlr_scene_output_build_state(output, &state, NULL), "build non-opaque direct scanout frame");
  ok &= check(
      wlr_scene_output_direct_scanout_status(output) == WLR_SCENE_DIRECT_SCANOUT_COMPOSITED,
      "a non-opaque top buffer does not scan out over visible lower entries"
  );
  ok &= check(wlr_scene_output_direct_scanout_buffer(output) == NULL, "no buffer is scanned out when composited");
  wlr_output_state_finish(&state);

  wlr_scene_buffer_set_opaque_region(top, &full);
  wlr_scene_buffer_set_opacity(top, 0.5f);
  pixman_region32_copy(&backdrop->node.visible, &full);
  pixman_region32_copy(&blur->node.visible, &full);
  pixman_region32_copy(&top->node.visible, &full);

  wlr_output_state_init(&state);
  ok &= check(wlr_scene_output_build_state(output, &state, NULL), "build translucent direct scanout frame");
  ok &= check(
      wlr_scene_output_direct_scanout_status(output) == WLR_SCENE_DIRECT_SCANOUT_COMPOSITED,
      "an opaque-region buffer with opacity below 1 does not scan out"
  );
  ok &= check(wlr_scene_output_direct_scanout_buffer(output) == NULL, "no translucent buffer is scanned out");
  wlr_output_state_finish(&state);

  pixman_region32_fini(&full);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// Window and backdrop effects can sample input covered by an opaque foreground node.
static bool test_occlusion(struct fixture* fixture) {
  bool ok = true;
  for (int backdrop = 0; backdrop < 2; ++backdrop) {
    struct wlr_scene* scene = wlr_scene_create();
    struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
    const float blue[4] = {0, 0, 1, 1}, red[4] = {1, 0, 0, 1}, white[4] = {1, 1, 1, 1};
    wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
    struct wlr_scene_node* effect;
    if (backdrop) {
      struct wlr_scene_rect* underneath = wlr_scene_rect_create(&scene->tree, 4, 8, white);
      wlr_scene_node_set_position(&underneath->node, 8, 4);
      effect = &wlr_scene_blur_create(&scene->tree, 8, 8)->node;
    } else {
      effect = &wlr_scene_rect_create(&scene->tree, 8, 8, white)->node;
    }
    wlr_scene_node_set_position(effect, 4, 4);
    struct wlr_scene_rect* cover = wlr_scene_rect_create(&scene->tree, 8, 8, red);
    wlr_scene_node_set_position(&cover->node, 8, 4);
    struct fx_effect_shader* mirror = fx_effect_shader_create(
        fixture->renderer, backdrop ? FX_EFFECT_BACKDROP : FX_EFFECT_WINDOW,
        backdrop ? "vec4 backdrop(vec2 uv) { return umbriel_sample(vec2(1.0 - uv.x, uv.y)); }"
                 : "vec4 window(vec2 uv) { return umbriel_sample(vec2(1.0 - uv.x, uv.y)); }",
        "occlusion"
    );
    ok &= check(mirror != NULL, "mirror program compiles");
    struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
    wlr_scene_node_set_animation(effect, FX_SLOT_WINDOW, mirror, &parameters);
    ok &= check(
        pixman_region32_contains_point(&effect->visible, 10, 8, NULL),
        "the covered half stays in the effect node's visible region"
    );

    struct wlr_output_state state;
    struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
    ok &= check(rendered != NULL, "scene renders");
    if (rendered != NULL) {
      uint8_t mirrored[4], covered[4];
      const bool pixels_read = fixture_read_pixel(fixture, rendered, 5, 8, mirrored)
          && fixture_read_pixel(fixture, rendered, 10, 8, covered);
      ok &= pixels_read;
      if (pixels_read) {
        ok &= check(
            mirrored[0] > 250 && mirrored[1] > 250 && mirrored[2] > 250,
            "the covered input is captured and mirrored into the left half"
        );
        ok &= check(covered[2] > 250 && covered[0] < 5 && covered[1] < 5, "the red rect still covers the right half");
      }
      wlr_buffer_unlock(rendered);
    }
    wlr_output_state_finish(&state);
    fx_effect_shader_unref(mirror);
    wlr_scene_node_destroy(&scene->tree.node);
  }
  return ok;
}

static struct wlr_swapchain* create_swapchain(struct fixture* fixture) {
  const struct wlr_drm_format* format = get_render_format(fixture, DRM_FORMAT_ARGB8888);
  return format != NULL ? wlr_swapchain_create(fixture->allocator, TEST_WIDTH, TEST_HEIGHT, format) : NULL;
}

// Builds a frame on `swapchain`, which outlives the frame so buffer age limits
// render damage, and acknowledges its damage as a commit would. The caller
// unlocks the returned buffer and finishes `state`.
static struct wlr_buffer* render_frame_pending(
    struct wlr_scene_output* scene_output, struct wlr_swapchain* swapchain, bool capture_pending,
    struct wlr_output_state* state
) {
  wlr_output_state_init(state);
  struct wlr_scene_output_state_options options = {.swapchain = swapchain, .effect_capture_pending = capture_pending};
  if (!wlr_scene_output_build_state(scene_output, state, &options) || state->buffer == NULL) {
    return NULL;
  }
  scene_output_acknowledge_damage(scene_output, state);
  return wlr_buffer_lock(state->buffer);
}

static struct wlr_buffer*
render_frame(struct wlr_scene_output* scene_output, struct wlr_swapchain* swapchain, struct wlr_output_state* state) {
  return render_frame_pending(scene_output, swapchain, false, state);
}

// The buffer on screen. Display backends keep it locked until the next page
// flip; the headless backend does not, so the test holds it.
static struct wlr_buffer* repeat_front;

static void hold_front(struct wlr_buffer* buffer) {
  if (buffer != NULL) {
    wlr_buffer_lock(buffer);
  }
  if (repeat_front != NULL) {
    wlr_buffer_unlock(repeat_front);
  }
  repeat_front = buffer;
}

// Builds a frame on `swapchain` and commits it to the fixture output, as the
// compositor does. Returns the committed buffer, held as the front buffer, or NULL.
static struct wlr_buffer* commit_frame(
    struct fixture* fixture, struct wlr_scene_output* scene_output, struct wlr_swapchain* swapchain,
    bool capture_pending
) {
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  struct wlr_scene_output_state_options options = {.swapchain = swapchain, .effect_capture_pending = capture_pending};
  struct wlr_buffer* buffer = NULL;
  if (wlr_scene_output_build_state(scene_output, &state, &options)
      && state.buffer != NULL
      && wlr_output_commit_state(fixture->output, &state)) {
    buffer = state.buffer;
    hold_front(buffer);
  }
  wlr_output_state_finish(&state);
  return buffer;
}

// A frame without damage commits the last composed buffer again instead of
// composing; damage, also damage only in the ring, captures and a foreign
// swapchain still compose.
static bool test_repeat_frame(struct fixture* fixture) {
  struct wlr_output_state enable;
  wlr_output_state_init(&enable);
  wlr_output_state_set_enabled(&enable, true);
  wlr_output_state_set_custom_mode(&enable, TEST_WIDTH, TEST_HEIGHT, 0);
  const bool enabled = wlr_output_commit_state(fixture->output, &enable);
  wlr_output_state_finish(&enable);
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct wlr_swapchain* other = create_swapchain(fixture);
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = scene != NULL ? wlr_scene_output_create(scene, fixture->output) : NULL;
  const float red[] = {1.0f, 0.0f, 0.0f, 1.0f};
  struct wlr_scene_rect* rect = scene != NULL ? wlr_scene_rect_create(&scene->tree, 4, 4, red) : NULL;
  bool ok =
      check(enabled && swapchain != NULL && other != NULL && scene_output != NULL && rect != NULL, "repeat setup");
  if (!ok) {
    goto out;
  }
  wlr_scene_node_set_position(&rect->node, 2, 2);

  struct wlr_buffer* first = commit_frame(fixture, scene_output, swapchain, false);
  ok &= check(first != NULL, "first frame composes and commits");
  struct wlr_buffer* repeat = commit_frame(fixture, scene_output, swapchain, false);
  ok &= check(repeat != NULL && repeat == first, "undamaged frame commits the last composed buffer again");

  wlr_output_lock_attach_render(fixture->output, true);
  struct wlr_buffer* copied = commit_frame(fixture, scene_output, swapchain, false);
  wlr_output_lock_attach_render(fixture->output, false);
  ok &= check(copied != NULL && copied != first, "screencopy lock composes a fresh frame");
  struct wlr_buffer* captured = commit_frame(fixture, scene_output, swapchain, true);
  ok &= check(captured != NULL && captured != copied, "pending image capture composes a fresh frame");
  struct wlr_buffer* foreign = commit_frame(fixture, scene_output, other, false);
  ok &= check(foreign != NULL && foreign != captured, "another swapchain composes a fresh frame");

  wlr_scene_node_set_position(&rect->node, 10, 2);
  struct wlr_buffer* moved = commit_frame(fixture, scene_output, other, false);
  ok &= check(moved != NULL && moved != foreign, "damage composes a fresh frame");
  struct wlr_buffer* settled = commit_frame(fixture, scene_output, other, false);
  ok &= check(settled == moved, "the next undamaged frame repeats the moved composition");
  uint8_t pixel[4];
  if (settled != NULL && fixture_read_display_pixel(fixture, settled, 11, 3, pixel)) {
    ok &= check(pixel[2] > 250 && pixel[0] < 5 && pixel[1] < 5, "repeated buffer shows the moved rect");
  } else {
    ok = false;
  }

  // A full repaint requested through the damage ring alone, as
  // Output::scheduleFullFrame does, leaves pending_commit_damage empty.
  wlr_damage_ring_add_whole(&scene_output->damage_ring);
  struct wlr_buffer* repainted = commit_frame(fixture, scene_output, other, false);
  ok &= check(repainted != NULL && repainted != settled, "damage only in the ring composes a fresh frame");
  struct wlr_buffer* after_repaint = commit_frame(fixture, scene_output, other, false);
  ok &= check(after_repaint == repainted, "the frame after the repaint repeats it");

  // Composing consumes the ring damage, so a frame that never reaches the output
  // must not let the next one fall back to the older buffer.
  wlr_damage_ring_add_whole(&scene_output->damage_ring);
  struct wlr_output_state dropped;
  wlr_output_state_init(&dropped);
  const struct wlr_scene_output_state_options options = {.swapchain = other};
  ok &= check(wlr_scene_output_build_state(scene_output, &dropped, &options), "dropped frame composes");
  wlr_output_state_finish(&dropped);
  struct wlr_buffer* retried = commit_frame(fixture, scene_output, other, false);
  ok &= check(retried != NULL && retried != after_repaint, "the frame after a dropped composition composes");

  struct wlr_output_state disable;
  wlr_output_state_init(&disable);
  wlr_output_state_set_enabled(&disable, false);
  ok &= check(
      wlr_output_commit_state(fixture->output, &disable) && scene_output->repeat_buffer == NULL,
      "a disabled output releases its last buffer"
  );
  wlr_output_state_finish(&disable);

out:
  hold_front(NULL);
  if (scene != NULL) {
    wlr_scene_node_destroy(&scene->tree.node);
  }
  wlr_swapchain_destroy(other);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

#define REPEAT_SCRATCH_MAX 16

static size_t scratch_snapshot(struct fixture* fixture, struct fx_framebuffer* out[REPEAT_SCRATCH_MAX]) {
  const struct fx_offscreen_buffers* fbos = fx_offscreen_buffers_try_get(fixture->output);
  if (fbos == NULL || fbos->scratch.count > REPEAT_SCRATCH_MAX) {
    return 0;
  }
  for (size_t i = 0; i < fbos->scratch.count; i++) {
    out[i] = fbos->scratch.entries[i].fb;
  }
  return fbos->scratch.count;
}

static bool
scratch_subset(struct fx_framebuffer* const* buffers, size_t count, struct fx_framebuffer* const* of, size_t of_count) {
  for (size_t i = 0; i < count; i++) {
    bool found = false;
    for (size_t j = 0; j < of_count && !found; j++) {
      found = buffers[i] == of[j];
    }
    if (!found) {
      return false;
    }
  }
  return true;
}

// A repeated frame renders nothing, like a frame that never came: it must not
// age the scratch pool. Otherwise a pointer moving over a still scene, which
// repeats every refresh, evicts the blur working set between two client
// commits, and every composition allocates and imports it again.
static bool test_repeat_frame_keeps_scratch(struct fixture* fixture) {
  struct wlr_output_state enable;
  wlr_output_state_init(&enable);
  wlr_output_state_set_enabled(&enable, true);
  wlr_output_state_set_custom_mode(&enable, TEST_WIDTH, TEST_HEIGHT, 0);
  const bool enabled = wlr_output_commit_state(fixture->output, &enable);
  wlr_output_state_finish(&enable);
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = scene != NULL ? wlr_scene_output_create(scene, fixture->output) : NULL;
  const float white[4] = {1, 1, 1, 1}, red[4] = {1, 0, 0, 1};
  struct wlr_scene_rect* background =
      scene != NULL ? wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, white) : NULL;
  struct wlr_scene_rect* beneath = scene != NULL ? wlr_scene_rect_create(&scene->tree, 4, 4, red) : NULL;
  struct wlr_scene_blur* blur = scene != NULL ? wlr_scene_blur_create(&scene->tree, 12, 12) : NULL;
  bool ok = check(
      enabled && swapchain != NULL && scene_output != NULL && background != NULL && beneath != NULL && blur != NULL,
      "repeat scratch setup"
  );
  if (!ok) {
    goto out;
  }
  wlr_scene_set_blur_data(scene, 2, 2, 0, 1, 1, 1);
  wlr_scene_node_set_position(&blur->node, 2, 2);

  // Compositions with damage beneath the blur settle the working set: once
  // buffer age allows partial damage, the blur also saves the pixels around it.
  for (int i = 0; i < 6; i++) {
    wlr_scene_node_set_position(&beneath->node, 4 + i, 4);
    ok &= check(commit_frame(fixture, scene_output, swapchain, false) != NULL, "blur frame composes");
  }
  struct fx_framebuffer* composed[REPEAT_SCRATCH_MAX];
  const size_t composed_count = scratch_snapshot(fixture, composed);
  ok &= check(composed_count > 0, "the blur leases scratch buffers");

  const struct wlr_buffer* last = repeat_front;
  for (int i = 0; i < FX_SCRATCH_IDLE_FRAME_LIMIT + 4; i++) {
    ok &= check(commit_frame(fixture, scene_output, swapchain, false) == last, "undamaged frame repeats");
  }
  struct fx_framebuffer* repeated[REPEAT_SCRATCH_MAX];
  const size_t repeated_count = scratch_snapshot(fixture, repeated);
  ok &= check(
      repeated_count == composed_count && scratch_subset(repeated, repeated_count, composed, composed_count),
      "repeated frames keep the scratch working set"
  );

  wlr_scene_node_set_position(&beneath->node, 6, 4);
  ok &= check(commit_frame(fixture, scene_output, swapchain, false) != last, "damage beneath the blur composes");
  struct fx_framebuffer* recomposed[REPEAT_SCRATCH_MAX];
  const size_t recomposed_count = scratch_snapshot(fixture, recomposed);
  ok &= check(
      recomposed_count > 0 && scratch_subset(recomposed, recomposed_count, composed, composed_count),
      "the next composition reuses the kept scratch buffers"
  );

out:
  hold_front(NULL);
  if (scene != NULL) {
    wlr_scene_node_destroy(&scene->tree.node);
  }
  wlr_swapchain_destroy(swapchain);
  return ok;
}

// Moving a node must replace its old pixels even when the scene background
// has alpha. Keep the swapchain alive and verify that the target is reused.
static bool test_background_clear(struct fixture* fixture) {
  static const float alphas[] = {0.0f, 0.5f, 1.0f};
  bool ok = true;
  for (size_t i = 0; i < sizeof(alphas) / sizeof(alphas[0]); ++i) {
    struct wlr_swapchain* swapchain = create_swapchain(fixture);
    struct wlr_scene* scene = wlr_scene_create();
    if (!check(swapchain != NULL && scene != NULL, "background clear scene and swapchain")) {
      wlr_swapchain_destroy(swapchain);
      if (scene != NULL) {
        wlr_scene_node_destroy(&scene->tree.node);
      }
      return false;
    }
    const float background[] = {0.0f, 0.0f, 0.0f, alphas[i]};
    const float red[] = {1.0f, 0.0f, 0.0f, 1.0f};
    wlr_scene_set_background_color(scene, background);
    struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
    struct wlr_scene_rect* rect = wlr_scene_rect_create(&scene->tree, 4, 4, red);
    if (!check(scene_output != NULL && rect != NULL, "background clear output and moving rect")) {
      wlr_swapchain_destroy(swapchain);
      wlr_scene_node_destroy(&scene->tree.node);
      return false;
    }
    wlr_scene_node_set_position(&rect->node, 2, 2);

    struct wlr_output_state state;
    struct wlr_buffer* before = render_frame(scene_output, swapchain, &state);
    uint8_t pixel[4];
    bool seeded = check(before != NULL, "initial background clear frame renders");
    if (before != NULL) {
      seeded &= fixture_read_display_pixel(fixture, before, 3, 3, pixel)
          && check(pixel[2] > 250 && pixel[0] < 5 && pixel[1] < 5, "old location initially contains the red rect");
      wlr_buffer_unlock(before);
    }
    wlr_output_state_finish(&state);
    ok &= seeded;

    wlr_scene_node_set_position(&rect->node, 10, 2);
    struct wlr_buffer* after = render_frame(scene_output, swapchain, &state);
    ok &= check(after != NULL, "moved background clear frame renders");
    if (after != NULL) {
      ok &= check(after == before, "moving the rect reuses the seeded framebuffer");
      if (seeded && fixture_read_display_pixel(fixture, after, 3, 3, pixel)) {
        const int alpha = lroundf(alphas[i] * 255.0f);
        if (!check(
                pixel[0] < 3 && pixel[1] < 3 && pixel[2] < 3 && abs(pixel[3] - alpha) <= 1,
                "old location is replaced by the configured background"
            )) {
          fprintf(
              stderr, "  background alpha %.2f: old location BGRA = %u,%u,%u,%u\n", alphas[i], pixel[0], pixel[1],
              pixel[2], pixel[3]
          );
          ok = false;
        }
      } else {
        ok = false;
      }
      ok &= fixture_read_display_pixel(fixture, after, 11, 3, pixel)
          && check(pixel[2] > 250 && pixel[0] < 5 && pixel[1] < 5, "new location contains the moved red rect");
      wlr_buffer_unlock(after);
    }
    wlr_output_state_finish(&state);
    wlr_swapchain_destroy(swapchain);
    wlr_scene_node_destroy(&scene->tree.node);
  }
  return ok;
}

// Creates an ARGB buffer filled with `color`, leaving `hole` (when non-empty) fully transparent.
static struct wlr_buffer*
create_mask_window_buffer(struct fixture* fixture, int width, int height, const float color[4], struct wlr_box hole) {
  struct wlr_buffer* buffer = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, width, height);
  if (buffer == NULL) {
    return NULL;
  }
  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(fixture->renderer, buffer, NULL);
  if (pass == NULL) {
    wlr_buffer_drop(buffer);
    return NULL;
  }
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = {0, 0, width, height},
          .color = {.r = color[0], .g = color[1], .b = color[2], .a = color[3]},
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );
  if (!wlr_box_empty(&hole)) {
    wlr_render_pass_add_rect(
        pass, &(struct wlr_render_rect_options){.box = hole, .color = {0}, .blend_mode = WLR_RENDER_BLEND_MODE_NONE}
    );
  }
  if (!wlr_render_pass_submit(pass)) {
    wlr_buffer_drop(buffer);
    return NULL;
  }
  return buffer;
}

// Two masked blurs share the target's stencil within one frame. The upper
// window has a hole on its edge where the lower window's mask is set; the
// upper blur must not draw there, exactly as if it had no blur at all.
static bool test_blur_mask_stacked(struct fixture* fixture, bool optimized) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct wlr_scene* scene = wlr_scene_create();
  const float lower_color[4] = {0.3f, 0.0f, 0.0f, 0.6f};
  const float upper_color[4] = {0.0f, 0.3f, 0.0f, 0.6f};
  const struct wlr_box lower_box = {.x = 2, .y = 1, .width = 12, .height = 8};
  const struct wlr_box upper_box = {.x = 4, .y = 2, .width = 6, .height = 4};
  const struct wlr_box hole = {.x = 0, .y = 0, .width = 2, .height = 4};
  struct wlr_buffer* lower_buffer =
      create_mask_window_buffer(fixture, lower_box.width, lower_box.height, lower_color, (struct wlr_box){0});
  struct wlr_buffer* upper_buffer =
      create_mask_window_buffer(fixture, upper_box.width, upper_box.height, upper_color, hole);
  bool ok = check(
      swapchain != NULL && scene != NULL && lower_buffer != NULL && upper_buffer != NULL,
      "stacked blur mask scene, buffers and swapchain"
  );
  struct wlr_scene_blur* upper_blur = NULL;
  struct wlr_scene_output* scene_output = NULL;
  if (ok) {
    scene_output = wlr_scene_output_create(scene, fixture->output);
    wlr_scene_output_set_direct_scanout_enabled(scene_output, false);
    const float white[4] = {1, 1, 1, 1};
    const float blue[4] = {0, 0, 1, 1};
    wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, white);
    struct wlr_scene_rect* stripe = wlr_scene_rect_create(&scene->tree, TEST_WIDTH / 2, TEST_HEIGHT, blue);
    wlr_scene_node_set_position(&stripe->node, TEST_WIDTH / 2, 0);
    if (optimized) {
      wlr_scene_optimized_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
    }
    wlr_scene_set_blur_data(scene, 1, 1, 0, 0.5f, 1, 1);
    const struct wlr_box boxes[2] = {lower_box, upper_box};
    struct wlr_buffer* buffers[2] = {lower_buffer, upper_buffer};
    for (int i = 0; i < 2; ++i) {
      // A window's own tree bounds the buffers its mask collects.
      struct wlr_scene_tree* tree = wlr_scene_tree_create(&scene->tree);
      wlr_scene_node_set_position(&tree->node, boxes[i].x, boxes[i].y);
      struct wlr_scene_blur* blur = wlr_scene_blur_create(tree, boxes[i].width, boxes[i].height);
      wlr_scene_blur_set_should_only_blur_bottom_layer(blur, optimized);
      struct wlr_scene_buffer* window = wlr_scene_buffer_create(tree, buffers[i]);
      wlr_scene_blur_set_transparency_mask_source(blur, window);
      wlr_scene_blur_set_ignore_alpha(blur, 0.4f);
      upper_blur = blur;
    }
  }

  uint8_t pixels[2][TEST_WIDTH * TEST_HEIGHT * 4] = {0};
  for (int pass = 0; ok && pass < 2; ++pass) {
    // Pass 1 renders the same scene without the upper blur: its hole must look the same.
    wlr_scene_node_set_enabled(&upper_blur->node, pass == 0);
    struct wlr_output_state state;
    for (int frame = 0; frame < 2; ++frame) {
      // A fresh frame on a used buffer: damage everything so both passes repaint the same pixels.
      scene_output_damage_whole(scene_output);
      struct wlr_buffer* rendered = render_frame(scene_output, swapchain, &state);
      ok &= check(rendered != NULL, "stacked blur mask frame renders");
      if (rendered != NULL && frame == 1) {
        ok &= check(
            read_buffer(fixture, rendered, DRM_FORMAT_ARGB8888, TEST_WIDTH * 4, pixels[pass]),
            "stacked blur mask readback"
        );
      }
      if (rendered != NULL) {
        wlr_buffer_unlock(rendered);
      }
      wlr_output_state_finish(&state);
    }
  }
  size_t mismatches = 0;
  for (int y = 0; ok && y < hole.height; ++y) {
    for (int x = 0; x < hole.width; ++x) {
      const int index = ((upper_box.y + hole.y + y) * TEST_WIDTH + upper_box.x + hole.x + x) * 4;
      if (memcmp(&pixels[0][index], &pixels[1][index], 4) != 0) {
        mismatches++;
      }
    }
  }
  if (mismatches != 0) {
    fprintf(stderr, "stacked blur mask optimized=%d: %zu hole pixels show the upper blur\n", optimized, mismatches);
  }
  ok &= check(mismatches == 0, "the upper blur leaves its hole alone");

  wlr_swapchain_destroy(swapchain);
  if (scene != NULL) {
    wlr_scene_node_destroy(&scene->tree.node);
  }
  if (lower_buffer != NULL) {
    wlr_buffer_drop(lower_buffer);
  }
  if (upper_buffer != NULL) {
    wlr_buffer_drop(upper_buffer);
  }
  return ok;
}

// A translucent window that commits a small change, as when the pointer hovers
// over it, repaints only that change. Its blur reads a transparency mask
// through the stencil; the stencil left by the previous frame must not leak into
// the new frame, so the damaged frame must match a full repaint pixel for pixel,
// with a live blur and with the optimized cache.
static bool test_blur_mask_damage(struct fixture* fixture) {
  bool ok = true;
  for (int optimized = 0; optimized < 2; ++optimized) {
    struct wlr_swapchain* swapchain = create_swapchain(fixture);
    struct wlr_swapchain* reference_swapchain = create_swapchain(fixture);
    struct wlr_scene* scene = wlr_scene_create();
    const float window_color[4] = {0.3f, 0.0f, 0.0f, 0.6f};
    // The window and its hole lie in the upper half, so a clear on vertically flipped rows misses both.
    const struct wlr_box window_box = {.x = 2, .y = 1, .width = 12, .height = 8};
    const struct wlr_box hole = {.x = 1, .y = 1, .width = 4, .height = 3};
    struct wlr_buffer* opaque =
        create_mask_window_buffer(fixture, window_box.width, window_box.height, window_color, (struct wlr_box){0});
    struct wlr_buffer* holed =
        create_mask_window_buffer(fixture, window_box.width, window_box.height, window_color, hole);
    if (!check(
            swapchain != NULL && reference_swapchain != NULL && scene != NULL && opaque != NULL && holed != NULL,
            "blur mask damage scene, buffers and swapchains"
        )) {
      wlr_swapchain_destroy(swapchain);
      wlr_swapchain_destroy(reference_swapchain);
      if (scene != NULL) {
        wlr_scene_node_destroy(&scene->tree.node);
      }
      if (opaque != NULL) {
        wlr_buffer_drop(opaque);
      }
      if (holed != NULL) {
        wlr_buffer_drop(holed);
      }
      return false;
    }
    struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
    wlr_scene_output_set_direct_scanout_enabled(scene_output, false);
    const float white[4] = {1, 1, 1, 1};
    const float blue[4] = {0, 0, 1, 1};
    wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, white);
    struct wlr_scene_rect* stripe = wlr_scene_rect_create(&scene->tree, TEST_WIDTH / 2, TEST_HEIGHT, blue);
    wlr_scene_node_set_position(&stripe->node, TEST_WIDTH / 2, 0);
    if (optimized) {
      wlr_scene_optimized_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
    }
    wlr_scene_set_blur_data(scene, 1, 1, 0, 0.5f, 1, 1);
    struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, window_box.width, window_box.height);
    wlr_scene_node_set_position(&blur->node, window_box.x, window_box.y);
    wlr_scene_blur_set_should_only_blur_bottom_layer(blur, optimized);
    struct wlr_scene_buffer* window = wlr_scene_buffer_create(&scene->tree, opaque);
    wlr_scene_node_set_position(&window->node, window_box.x, window_box.y);
    wlr_scene_blur_set_transparency_mask_source(blur, window);
    wlr_scene_blur_set_ignore_alpha(blur, 0.4f);

    struct wlr_output_state state;
    struct wlr_buffer* seeded = NULL;
    // The first frame may rebuild the optimized cache; the second draws from it.
    for (int frame = 0; frame < 2; ++frame) {
      struct wlr_buffer* rendered = render_frame(scene_output, swapchain, &state);
      ok &= check(rendered != NULL, "blur mask seed frame renders");
      if (rendered != NULL) {
        seeded = rendered;
        wlr_buffer_unlock(rendered);
      }
      wlr_output_state_finish(&state);
    }

    pixman_region32_t damage;
    pixman_region32_init_rect(&damage, hole.x, hole.y, hole.width, hole.height);
    wlr_scene_buffer_set_buffer_with_damage(window, holed, &damage);
    pixman_region32_fini(&damage);

    uint8_t damaged[TEST_WIDTH * TEST_HEIGHT * 4] = {0};
    uint8_t full[TEST_WIDTH * TEST_HEIGHT * 4] = {0};
    struct wlr_buffer* partial = render_frame(scene_output, swapchain, &state);
    ok &= check(partial != NULL, "blur mask damaged frame renders");
    if (partial != NULL) {
      ok &= check(partial == seeded, "the damaged frame reuses the seeded framebuffer");
      ok &=
          check(read_buffer(fixture, partial, DRM_FORMAT_ARGB8888, TEST_WIDTH * 4, damaged), "damaged frame readback");
      wlr_buffer_unlock(partial);
    }
    wlr_output_state_finish(&state);

    // A fresh swapchain has no history, so this frame repaints everything.
    struct wlr_buffer* repaint = render_frame(scene_output, reference_swapchain, &state);
    ok &= check(repaint != NULL, "blur mask reference frame renders");
    if (repaint != NULL) {
      ok &= check(read_buffer(fixture, repaint, DRM_FORMAT_ARGB8888, TEST_WIDTH * 4, full), "reference readback");
      wlr_buffer_unlock(repaint);
    }
    wlr_output_state_finish(&state);

    // The hole shows the unblurred backdrop; the window around it shows the darkened blur.
    const uint8_t* in_hole = &full[((window_box.y + hole.y + 1) * TEST_WIDTH + window_box.x + hole.x + 1) * 4];
    const uint8_t* in_window = &full[((window_box.y + 6) * TEST_WIDTH + window_box.x + 4) * 4];
    ok &= check(in_hole[0] == 255 && in_hole[1] == 255, "the hole shows the white backdrop without blur");
    ok &= check(in_window[1] < 200, "the window shows the darkened blur");
    size_t mismatches = 0;
    for (int i = 0; i < TEST_WIDTH * TEST_HEIGHT; ++i) {
      if (memcmp(&damaged[i * 4], &full[i * 4], 4) != 0) {
        if (mismatches++ == 0) {
          fprintf(
              stderr,
              "blur mask damage optimized=%d first mismatch at %d,%d: damaged BGRA %u,%u,%u,%u full %u,%u,%u,%u\n",
              optimized, i % TEST_WIDTH, i / TEST_WIDTH, damaged[i * 4], damaged[i * 4 + 1], damaged[i * 4 + 2],
              damaged[i * 4 + 3], full[i * 4], full[i * 4 + 1], full[i * 4 + 2], full[i * 4 + 3]
          );
        }
      }
    }
    if (mismatches != 0) {
      fprintf(stderr, "blur mask damage optimized=%d: %zu pixels differ from a full repaint\n", optimized, mismatches);
    }
    ok &= check(mismatches == 0, "the damaged frame matches a full repaint");

    wlr_swapchain_destroy(swapchain);
    wlr_swapchain_destroy(reference_swapchain);
    wlr_scene_node_destroy(&scene->tree.node);
    wlr_buffer_drop(opaque);
    wlr_buffer_drop(holed);
    ok &= test_blur_mask_stacked(fixture, optimized);
  }
  return ok;
}

// Renders the whole output twice on `swapchain` and reads the second frame.
static bool render_whole_frame(
    struct fixture* fixture, struct wlr_scene_output* scene_output, struct wlr_swapchain* swapchain, uint8_t* pixels
) {
  bool ok = true;
  for (int frame = 0; frame < 2; ++frame) {
    struct wlr_output_state state;
    scene_output_damage_whole(scene_output);
    struct wlr_buffer* rendered = render_frame(scene_output, swapchain, &state);
    ok &= check(rendered != NULL, "opaque cover frame renders");
    if (rendered != NULL && frame == 1) {
      ok &= check(read_buffer(fixture, rendered, DRM_FORMAT_ARGB8888, TEST_WIDTH * 4, pixels), "opaque cover readback");
    }
    if (rendered != NULL) {
      wlr_buffer_unlock(rendered);
    }
    wlr_output_state_finish(&state);
  }
  return ok;
}

enum opaque_cover_layout {
  OPAQUE_COVER_SINGLE,
  OPAQUE_COVER_SPLIT,
  OPAQUE_COVER_HOLE,
  OPAQUE_COVER_CROPPED,
  OPAQUE_COVER_LOW_OPACITY,
  OPAQUE_COVER_SMOOTH_CORNER,
  OPAQUE_COVER_PARTIAL,
  OPAQUE_COVER_LAYOUT_COUNT,
};

static const char* const opaque_cover_layout_names[OPAQUE_COVER_LAYOUT_COUNT] = {
    "single", "split", "hole", "cropped", "low-opacity", "smooth-corner", "partial",
};

// Renders a translucent window over a two-colored background with a transparency-masked blur behind it, and reads
// the result into `pixels`. `declare_opaque` sets the opaque region each buffer's content supports; without it the
// blur always draws the full mask, which is the reference the opaque-cover path must match.
static bool render_opaque_cover_scene(
    struct fixture* fixture, enum opaque_cover_layout layout, bool rounded_clip, bool optimized, bool declare_opaque,
    uint8_t* pixels
) {
  // A smooth corner still bends the edge past its radius, so that window is large and shows its top edge from there.
  const bool smooth_corner = layout == OPAQUE_COVER_SMOOTH_CORNER;
  const struct wlr_box window_box = smooth_corner ? (struct wlr_box){.x = -32, .y = 1, .width = 128, .height = 128}
                                                  : (struct wlr_box){.x = 1, .y = 1, .width = 9, .height = 8};
  const int radius = smooth_corner ? 32 : 3;
  // The partial window is smaller than its blur, and only its right part is opaque.
  const bool partial = layout == OPAQUE_COVER_PARTIAL;
  const struct wlr_box content = partial ? (struct wlr_box){.x = 1, .y = 1, .width = 5, .height = 4}
                                         : (struct wlr_box){.width = window_box.width, .height = window_box.height};
  const struct wlr_box hole = partial ? (struct wlr_box){.width = 1, .height = content.height}
                                      : (struct wlr_box){.x = 1, .y = 1, .width = 3, .height = 2};
  const float window_color[4] = {0.3f, 0.0f, 0.0f, 1.0f};
  // The cropped window is nearly opaque, with a threshold its bilinear edge falls below. It stays translucent, since
  // the scene draws a fully opaque buffer without blending at all, whatever the blur does.
  const float ignore_alpha = layout == OPAQUE_COVER_CROPPED ? 0.9f : 0.4f;
  float opacity = 0.6f;
  if (layout == OPAQUE_COVER_LOW_OPACITY) {
    opacity = 0.39f;
  } else if (layout == OPAQUE_COVER_CROPPED) {
    opacity = 0.99f;
  }

  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_buffer* buffers[2] = {NULL, NULL};
  bool ok = check(swapchain != NULL && scene != NULL, "opaque cover scene and swapchain");
  struct wlr_scene_tree* tree = NULL;
  struct wlr_scene_blur* blur = NULL;
  if (ok) {
    struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
    wlr_scene_output_set_direct_scanout_enabled(scene_output, false);
    const float white[4] = {1, 1, 1, 1};
    const float blue[4] = {0, 0, 1, 1};
    wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, white);
    // One-pixel stripes make the blur differ from the background everywhere, so any pixel the blur wrongly draws
    // or drops shows.
    for (int x = 0; x < TEST_WIDTH; x += 2) {
      struct wlr_scene_rect* stripe = wlr_scene_rect_create(&scene->tree, 1, TEST_HEIGHT, blue);
      wlr_scene_node_set_position(&stripe->node, x, 0);
    }
    if (optimized) {
      wlr_scene_optimized_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT);
    }
    wlr_scene_set_blur_data(scene, 1, 1, 0, 0.5f, 1, 1);
    tree = wlr_scene_tree_create(&scene->tree);
    wlr_scene_node_set_position(&tree->node, window_box.x, window_box.y);
    blur = wlr_scene_blur_create(tree, window_box.width, window_box.height);
    wlr_scene_blur_set_should_only_blur_bottom_layer(blur, optimized);
    if (rounded_clip) {
      // Windows round their blur through the clipped region, as surface_blur.cpp sets it up.
      wlr_scene_blur_set_clipped_region(
          blur,
          (struct clipped_region){
              .area = {0, 0, window_box.width, window_box.height}, .corners = corner_radii_all(radius), .inside = true
          }
      );
    } else {
      wlr_scene_blur_set_corner_radius(blur, radius);
    }

    struct wlr_scene_buffer* first = NULL;
    switch (layout) {
    case OPAQUE_COVER_SINGLE:
    case OPAQUE_COVER_LOW_OPACITY:
    case OPAQUE_COVER_SMOOTH_CORNER:
    case OPAQUE_COVER_HOLE:
    case OPAQUE_COVER_PARTIAL: {
      const struct wlr_box no_hole = {0};
      buffers[0] = create_mask_window_buffer(
          fixture, content.width, content.height, window_color, layout == OPAQUE_COVER_HOLE || partial ? hole : no_hole
      );
      ok &= check(buffers[0] != NULL, "opaque cover window buffer");
      if (ok) {
        first = wlr_scene_buffer_create(tree, buffers[0]);
        wlr_scene_node_set_position(&first->node, content.x, content.y);
        wlr_scene_buffer_set_opacity(first, opacity);
        if (declare_opaque) {
          pixman_region32_t region;
          pixman_region32_init_rect(&region, 0, 0, content.width, content.height);
          if (layout == OPAQUE_COVER_HOLE || partial) {
            pixman_region32_t hole_region;
            pixman_region32_init_rect(&hole_region, hole.x, hole.y, hole.width, hole.height);
            pixman_region32_subtract(&region, &region, &hole_region);
            pixman_region32_fini(&hole_region);
          }
          wlr_scene_buffer_set_opaque_region(first, &region);
          pixman_region32_fini(&region);
        }
      }
      break;
    }
    case OPAQUE_COVER_SPLIT: {
      // A main surface and a subsurface below it, which only cover the blur together.
      const int top_height = window_box.height / 2;
      const int heights[2] = {top_height, window_box.height - top_height};
      for (int i = 0; i < 2 && ok; ++i) {
        buffers[i] =
            create_mask_window_buffer(fixture, window_box.width, heights[i], window_color, (struct wlr_box){0});
        ok &= check(buffers[i] != NULL, "opaque cover split buffer");
        if (!ok) {
          break;
        }
        struct wlr_scene_buffer* part = wlr_scene_buffer_create(tree, buffers[i]);
        wlr_scene_node_set_position(&part->node, 0, i == 0 ? 0 : top_height);
        wlr_scene_buffer_set_opacity(part, opacity);
        if (declare_opaque) {
          pixman_region32_t region;
          pixman_region32_init_rect(&region, 0, 0, window_box.width, heights[i]);
          wlr_scene_buffer_set_opaque_region(part, &region);
          pixman_region32_fini(&region);
        }
        if (i == 0) {
          first = part;
        }
      }
      break;
    }
    case OPAQUE_COVER_CROPPED: {
      // A viewport crops a transparent margin off the buffer: only the visible content is opaque.
      const struct wlr_box visible = {.x = 1, .y = 1, .width = window_box.width, .height = window_box.height};
      buffers[0] = create_mask_window_buffer(
          fixture, window_box.width + 2, window_box.height + 2, window_color, (struct wlr_box){0}
      );
      ok &= check(buffers[0] != NULL, "opaque cover cropped buffer");
      if (ok) {
        struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(fixture->renderer, buffers[0], NULL);
        ok &= check(pass != NULL, "opaque cover cropped margin pass");
        if (ok) {
          pixman_region32_t margin;
          pixman_region32_init_rect(&margin, 0, 0, window_box.width + 2, window_box.height + 2);
          pixman_region32_t inner;
          pixman_region32_init_rect(&inner, visible.x, visible.y, visible.width, visible.height);
          pixman_region32_subtract(&margin, &margin, &inner);
          pixman_region32_fini(&inner);
          wlr_render_pass_add_rect(
              pass,
              &(struct wlr_render_rect_options){
                  .box = {0, 0, window_box.width + 2, window_box.height + 2},
                  .color = {0},
                  .clip = &margin,
                  .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
              }
          );
          pixman_region32_fini(&margin);
          ok &= check(wlr_render_pass_submit(pass), "opaque cover cropped margin submits");
        }
      }
      if (ok) {
        first = wlr_scene_buffer_create(tree, buffers[0]);
        wlr_scene_buffer_set_source_box(first, &(struct wlr_fbox){visible.x, visible.y, visible.width, visible.height});
        wlr_scene_buffer_set_dest_size(first, window_box.width, window_box.height);
        wlr_scene_buffer_set_opacity(first, opacity);
        if (declare_opaque) {
          pixman_region32_t region;
          pixman_region32_init_rect(&region, 0, 0, window_box.width, window_box.height);
          wlr_scene_buffer_set_opaque_region(first, &region);
          pixman_region32_fini(&region);
        }
      }
      break;
    }
    case OPAQUE_COVER_LAYOUT_COUNT:
      break;
    }
    if (ok) {
      wlr_scene_blur_set_transparency_mask_source(blur, first);
      wlr_scene_blur_set_ignore_alpha(blur, ignore_alpha);
      ok &= render_whole_frame(fixture, scene_output, swapchain, pixels);
    }
  }

  wlr_swapchain_destroy(swapchain);
  if (scene != NULL) {
    wlr_scene_node_destroy(&scene->tree.node);
  }
  for (int i = 0; i < 2; ++i) {
    if (buffers[i] != NULL) {
      wlr_buffer_drop(buffers[i]);
    }
  }
  return ok;
}

static bool configure_output(struct fixture* fixture, float scale, enum wl_output_transform transform) {
  struct wlr_output_state output_state;
  wlr_output_state_init(&output_state);
  wlr_output_state_set_scale(&output_state, scale);
  wlr_output_state_set_transform(&output_state, transform);
  const bool committed = wlr_output_commit_state(fixture->output, &output_state);
  wlr_output_state_finish(&output_state);
  return check(committed, "output configuration commits");
}

// A translucent window whose buffers fill the blurred area with opaque content passes every pixel there through
// the transparency mask, so the blur composites those pixels without the stencil and masks only where coverage is
// not certain: at rounded clip corners, in holes the opaque region leaves out, under buffers too faint for the
// threshold, under cropped buffers whose sampled edge may blend in transparent texels, and around partly opaque
// buffers smaller than the blur. The result must match the fully masked blur pixel for pixel, at an integer and a
// fractional scale and under a rotated output.
static bool test_blur_mask_opaque_cover(struct fixture* fixture) {
  struct output_config {
    float scale;
    enum wl_output_transform transform;
  };
  const struct output_config configs[] = {
      {1.0f, WL_OUTPUT_TRANSFORM_NORMAL},
      {4.0f / 3.0f, WL_OUTPUT_TRANSFORM_90},
      {1.5f, WL_OUTPUT_TRANSFORM_FLIPPED_180},
  };
  bool ok = true;
  for (size_t c = 0; c < sizeof(configs) / sizeof(configs[0]) && ok; ++c) {
    ok &= configure_output(fixture, configs[c].scale, configs[c].transform);
    for (int layout = 0; layout < OPAQUE_COVER_LAYOUT_COUNT && ok; ++layout) {
      for (int rounded_clip = 0; rounded_clip < 2 && ok; ++rounded_clip) {
        for (int optimized = 0; optimized < 2 && ok; ++optimized) {
          uint8_t masked[TEST_WIDTH * TEST_HEIGHT * 4] = {0};
          uint8_t covered[TEST_WIDTH * TEST_HEIGHT * 4] = {0};
          ok &= render_opaque_cover_scene(fixture, layout, rounded_clip, optimized, false, masked);
          ok = ok && render_opaque_cover_scene(fixture, layout, rounded_clip, optimized, true, covered);
          size_t mismatches = 0;
          for (size_t i = 0; ok && i < sizeof(masked); i += 4) {
            mismatches += memcmp(&masked[i], &covered[i], 4) != 0;
          }
          if (mismatches != 0) {
            fprintf(
                stderr, "opaque cover scale=%.3f transform=%d %s rounded_clip=%d optimized=%d: %zu pixels differ\n",
                configs[c].scale, configs[c].transform, opaque_cover_layout_names[layout], rounded_clip, optimized,
                mismatches
            );
          }
          ok &= check(mismatches == 0, "an opaque-covered blur matches the masked blur");
        }
      }
    }
  }
  return ok;
}

static bool configure_fractional_output(struct fixture* fixture) {
  return configure_output(fixture, 1.5f, WL_OUTPUT_TRANSFORM_NORMAL);
}

// Fractional motion and resizing must reach physical pixels between integer
// logical positions, including under a translated output and nested transforms.
static bool test_fractional_geometry(struct fixture* fixture) {
  if (!configure_fractional_output(fixture)) {
    return false;
  }
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct wlr_scene* scene = wlr_scene_create();
  if (!check(swapchain != NULL && scene != NULL, "fractional geometry scene and swapchain")) {
    wlr_swapchain_destroy(swapchain);
    if (scene != NULL) {
      wlr_scene_node_destroy(&scene->tree.node);
    }
    return false;
  }
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  struct wlr_scene_tree* root = wlr_scene_tree_create(&scene->tree);
  wlr_scene_output_set_position(output, 100, -20);
  wlr_scene_node_set_position(&root->node, 100, -20);
  const float green[] = {0, 1, 0, 1};
  const float red[] = {1, 0, 0, 1};
  // Matching the clear color must not cull a fractional rect over the green backdrop.
  wlr_scene_set_background_color(scene, red);
  struct wlr_scene_rect* background = wlr_scene_rect_create(root, 10, 10, green);
  struct wlr_scene_tree* parent = wlr_scene_tree_create(root);
  struct wlr_scene_rect* rect = wlr_scene_rect_create(parent, 2, 2, red);
  wlr_scene_node_set_position(&rect->node, 2, 2);
  const struct {
    double parent_offset, offset, width;
    bool clipped;
    int left, right;
  } frames[] = {
      {0.0, 0.0, 2.0, false, 3, 6},
      {0.2, 0.2, 2.4, false, 4, 7},
      {0.2, 0.2, 4.0, true, 4, 6},
      {-0.2, -0.2, 2.0, false, 2, 5},
      // Cancelling translations leave the parent's clip at a fractional edge.
      {-0.5, 0.5, 2.0, true, 3, 5},
      {0.0, 0.0, 2.0, false, 3, 6},
  };
  bool ok = true;
  for (size_t i = 0; i < sizeof(frames) / sizeof(frames[0]); ++i) {
    ok &= wlr_scene_node_set_fractional_transform(&parent->node, frames[i].parent_offset, 0, 1, 1);
    ok &= wlr_scene_node_set_fractional_transform(&rect->node, frames[i].offset, 0, frames[i].width / 2, 1);
    const struct wlr_box clip = {0, 0, 4, 10};
    wlr_scene_tree_set_clip(parent, frames[i].clipped ? &clip : NULL);
    struct wlr_output_state state;
    struct wlr_buffer* buffer = render_frame(output, swapchain, &state);
    ok &= check(buffer != NULL, "fractional geometry frame renders");
    if (buffer != NULL) {
      for (int x = 0; x < 9; ++x) {
        uint8_t pixel[4];
        const bool inside = x >= frames[i].left && x < frames[i].right;
        const bool read = fixture_read_display_pixel(fixture, buffer, x, 4, pixel);
        ok &= read
            && check(
                  inside ? pixel[2] > 250 && pixel[1] < 5 : pixel[1] > 250 && pixel[2] < 5,
                  "physical edges move and resize without leaving stale pixels or escaping the clip"
            );
      }
      wlr_buffer_unlock(buffer);
    }
    wlr_output_state_finish(&state);
    if (i == 1) {
      double sx, sy;
      ok &= check(
          wlr_scene_node_at(&scene->tree.node, 102.3, -17, &sx, &sy) == &background->node,
          "input falls through before the fractional edge"
      );
      ok &= check(
          wlr_scene_node_at(&scene->tree.node, 102.5, -17, &sx, &sy) == &rect->node && fabs(sx - 1.0 / 12.0) < 0.00001,
          "input follows the fractional presentation and returns local coordinates"
      );
    }
    if (frames[i].clipped) {
      ok &= check(
          wlr_scene_node_at(&scene->tree.node, 104 + frames[i].parent_offset + 0.1, -17, NULL, NULL)
              == &background->node,
          "input falls through beyond the transformed ancestor clip"
      );
    }
  }
  // A correction on only y must retain the exact physical right edge on x.
  wlr_scene_set_background_color(scene, green);
  wlr_scene_tree_set_clip(parent, NULL);
  wlr_scene_rect_set_size(rect, (int)(TEST_WIDTH / 1.5) - 2, 2);
  ok &= wlr_scene_node_set_fractional_transform(&rect->node, 0, 0.2, 1, 1);
  struct wlr_output_state state;
  struct wlr_buffer* rendered = render_frame(output, swapchain, &state);
  ok &= check(rendered != NULL, "fractional output-edge frame renders");
  if (rendered != NULL) {
    uint8_t pixel[4];
    ok &= fixture_read_display_pixel(fixture, rendered, TEST_WIDTH - 1, 4, pixel)
        && check(pixel[2] > 250 && pixel[1] < 5, "fractional geometry retains the output's final pixel");
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);

  // Touching rects under a shared fractional transform must not leak a 1 px
  // seam at a half-integer physical boundary due to separate x/width scaling.
  const float blue[] = {0, 0, 1, 1};
  wlr_scene_node_set_enabled(&rect->node, false);
  struct wlr_scene_tree* seam_tree = wlr_scene_tree_create(root);
  struct wlr_scene_rect* tile_a = wlr_scene_rect_create(seam_tree, 3, 4, red);
  struct wlr_scene_rect* tile_b = wlr_scene_rect_create(seam_tree, 3, 4, blue);
  wlr_scene_node_set_position(&tile_a->node, 1, 2);
  wlr_scene_node_set_position(&tile_b->node, 4, 2);
  const double seam_scale = 1.3;
  const double seam_dx = 5.5 / 1.5 - 4.0 * seam_scale;
  ok &= wlr_scene_node_set_fractional_transform(&seam_tree->node, seam_dx, 0, seam_scale, 1);
  struct wlr_output_state seam_state;
  struct wlr_buffer* seam_rendered = render_frame(output, swapchain, &seam_state);
  ok &= check(seam_rendered != NULL, "fractional touching-tile seam frame renders");
  if (seam_rendered != NULL) {
    uint8_t pixel[4];
    ok &= fixture_read_display_pixel(fixture, seam_rendered, 5, 4, pixel)
        && check(pixel[1] < 5, "touching rects under shared fractional transform do not leak backdrop");
    wlr_buffer_unlock(seam_rendered);
  }
  wlr_output_state_finish(&seam_state);

  // Pure translation (scale = 1) must preserve each tile's static physical
  // width and keep adjacent tiles sealed across sub-pixel displacements.
  const double pure_offsets[] = {0.0, 0.2, 0.35, 0.5, 0.7, 1.0, -0.35};
  for (size_t i = 0; i < sizeof(pure_offsets) / sizeof(pure_offsets[0]); ++i) {
    const double dx = pure_offsets[i];
    const int tx = round(dx * 1.5);
    ok &= wlr_scene_node_set_fractional_translation(&seam_tree->node, dx, 0);
    struct wlr_output_state pure_state;
    struct wlr_buffer* pure_rendered = render_frame(output, swapchain, &pure_state);
    ok &= check(pure_rendered != NULL, "pure-translation frame renders");
    if (pure_rendered != NULL) {
      int red_count = 0;
      int blue_count = 0;
      int green_between = 0;
      const int seam_x = (int)round(4 * 1.5) + tx;
      for (int x = 0; x < TEST_WIDTH; ++x) {
        uint8_t pixel[4];
        if (!fixture_read_display_pixel(fixture, pure_rendered, x, 4, pixel)) {
          ok = false;
          continue;
        }
        if (pixel[2] > 250 && pixel[1] < 5 && pixel[0] < 5) {
          red_count++;
        } else if (pixel[0] > 250 && pixel[1] < 5 && pixel[2] < 5) {
          blue_count++;
        } else if (x >= seam_x - 1 && x <= seam_x && pixel[1] > 250) {
          green_between++;
        }
      }
      // tile_a: [1, 4) -> round(1.5)=2 .. round(6.0)=6 -> width 4.
      // tile_b: [4, 7) -> round(6.0)=6 .. round(10.5)=11 -> width 5.
      ok &= check(red_count == 4 && blue_count == 5, "pure translation keeps physical tile widths invariant");
      ok &= check(green_between == 0, "pure translation keeps adjacent tiles sealed");
      wlr_buffer_unlock(pure_rendered);
    }
    wlr_output_state_finish(&pure_state);
  }

  // Outward bounds for pure translation must cover round(R*s) + round(m*s)
  // even when m is an exact integer (e.g. R=2, m=2, s=1.25 -> 3 + 3 = 6 > 5).
  struct wlr_output_state scale_state;
  wlr_output_state_init(&scale_state);
  wlr_output_state_set_scale(&scale_state, 1.25f);
  ok &= check(wlr_output_commit_state(fixture->output, &scale_state), "1.25x scale commits for outward bounds check");
  wlr_output_state_finish(&scale_state);
  wlr_scene_node_set_enabled(&seam_tree->node, false);
  wlr_scene_node_set_enabled(&rect->node, true);
  wlr_scene_rect_set_size(rect, 2, 2);
  wlr_scene_node_set_position(&rect->node, 0, 0);
  ok &= wlr_scene_node_set_fractional_transform(&parent->node, 0, 0, 1, 1);
  ok &= wlr_scene_node_set_fractional_translation(&rect->node, 2, 0);
  struct wlr_output_state bound_state;
  struct wlr_buffer* bound_rendered = render_frame(output, swapchain, &bound_state);
  ok &= check(bound_rendered != NULL, "pure-translation outward-bounds frame renders");
  if (bound_rendered != NULL) {
    uint8_t pixel[4];
    ok &= fixture_read_display_pixel(fixture, bound_rendered, 5, 1, pixel)
        && check(pixel[2] > 250 && pixel[1] < 5, "pure translation outward bounds do not clip R=2 m=2 s=1.25 edge");
    wlr_buffer_unlock(bound_rendered);
  }
  wlr_output_state_finish(&bound_state);

  wlr_swapchain_destroy(swapchain);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// A snapshot outside its live workspace retains both the frame's inherited
// correction and the presentation of a separately pooled shadow.
static bool test_fractional_snapshot(struct fixture* fixture) {
  if (!configure_fractional_output(fixture)) {
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  if (!check(scene != NULL && swapchain != NULL, "snapshot scene and swapchain")) {
    if (scene != NULL) {
      wlr_scene_node_destroy(&scene->tree.node);
    }
    wlr_swapchain_destroy(swapchain);
    return false;
  }
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  wlr_scene_output_set_position(output, 100, -20);
  struct wlr_scene_tree* root = wlr_scene_tree_create(&scene->tree);
  wlr_scene_node_set_position(&root->node, 100, -20);
  const float blue[] = {0, 0, 1, 1}, green[] = {0, 1, 0, 1}, red[] = {1, 0, 0, 1};
  wlr_scene_rect_create(root, 12, 12, blue);
  struct wlr_scene_tree* workspace = wlr_scene_tree_create(root);
  struct wlr_scene_tree* live = wlr_scene_tree_create(workspace);
  wlr_scene_node_set_position(&live->node, 2, 2);
  bool ok = wlr_scene_node_set_fractional_transform(&workspace->node, 0.2, -0.2, 1.25, 1.1);
  ok &= wlr_scene_node_set_fractional_transform(&live->node, 0.2, 0.3, 1.2, 1.25);
  struct wlr_scene_rect* shadow = wlr_scene_rect_create(live, 4, 4, green);
  wlr_scene_node_set_position(&shadow->node, -1, -1);
  wlr_scene_rect_create(live, 2, 2, red);
  uint8_t reference[TEST_HEIGHT][TEST_WIDTH][4] = {0};
  struct wlr_output_state state;
  struct wlr_buffer* rendered = render_frame(output, swapchain, &state);
  ok &= check(rendered != NULL, "live fractional frame renders");
  if (rendered != NULL) {
    for (int y = 0; y < TEST_HEIGHT; ++y) {
      for (int x = 0; x < TEST_WIDTH; ++x) {
        ok &= fixture_read_display_pixel(fixture, rendered, x, y, reference[y][x]);
      }
    }
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);

  struct wlr_scene_tree* destination = wlr_scene_tree_create(root);
  ok &= wlr_scene_node_set_fractional_transform(&destination->node, -0.1, 0.1, 0.9, 0.8);
  struct wlr_scene_tree* snapshot = wlr_scene_tree_create(destination);
  wlr_scene_node_set_position(&snapshot->node, 2, 2);
  ok &= wlr_scene_node_copy_fractional_transform_for_snapshot(&snapshot->node, &live->node);
  wlr_scene_rect_create(snapshot, 2, 2, red);
  struct wlr_scene_tree* pooled_shadow = wlr_scene_tree_create(root);
  wlr_scene_node_set_position(&pooled_shadow->node, 2, 2);
  ok &= wlr_scene_node_copy_fractional_transform_for_snapshot(&pooled_shadow->node, &snapshot->node);
  shadow = wlr_scene_rect_create(pooled_shadow, 4, 4, green);
  wlr_scene_node_set_position(&shadow->node, -1, -1);
  wlr_scene_node_place_below(&pooled_shadow->node, &destination->node);
  wlr_scene_node_destroy(&workspace->node);
  rendered = render_frame(output, swapchain, &state);
  ok &= check(rendered != NULL, "frozen fractional frame renders");
  if (rendered != NULL) {
    for (int y = 0; y < TEST_HEIGHT; ++y) {
      for (int x = 0; x < TEST_WIDTH; ++x) {
        uint8_t pixel[4];
        ok &= fixture_read_display_pixel(fixture, rendered, x, y, pixel)
            && check(memcmp(pixel, reference[y][x], sizeof(pixel)) == 0, "snapshot preserves every physical pixel");
      }
    }
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

// Large enough that a scaled-down node still has a middle between its unscaled radii.
enum { OCCLUDER_SIZE = 40 };

enum rounded_occluder { ROUNDED_RECT, ROUNDED_CLIP, ROUNDED_BUFFER, ROUNDED_OCCLUDER_COUNT };

static struct wlr_scene_node*
create_rounded_occluder(struct wlr_scene* scene, enum rounded_occluder kind, struct wlr_buffer* source, int radius) {
  const float red[] = {1, 0, 0, 1};
  const struct wlr_box inset = {2, 2, OCCLUDER_SIZE - 4, OCCLUDER_SIZE - 4};
  if (kind == ROUNDED_BUFFER) {
    struct wlr_scene_buffer* buffer = wlr_scene_buffer_create(&scene->tree, source);
    pixman_region32_t opaque;
    pixman_region32_init_rect(&opaque, 0, 0, OCCLUDER_SIZE, OCCLUDER_SIZE);
    wlr_scene_buffer_set_dest_size(buffer, OCCLUDER_SIZE, OCCLUDER_SIZE);
    wlr_scene_buffer_set_opaque_region(buffer, &opaque);
    pixman_region32_fini(&opaque);
    wlr_scene_buffer_set_corner_radii(buffer, corner_radii_all(radius));
    wlr_scene_buffer_set_corner_box(buffer, &inset);
    return &buffer->node;
  }
  struct wlr_scene_rect* rect = wlr_scene_rect_create(&scene->tree, OCCLUDER_SIZE, OCCLUDER_SIZE, red);
  if (kind == ROUNDED_RECT) {
    wlr_scene_rect_set_corner_radius(rect, radius);
  } else {
    wlr_scene_rect_set_clipped_region(
        rect, (struct clipped_region){.area = inset, .corners = corner_radii_all(radius), .inside = true}
    );
  }
  return &rect->node;
}

// A scaled rounded node hides what lies under its middle, and never what shows through its corners: the frame matches
// one drawn without occlusion culling.
static bool test_fractional_occlusion(struct fixture* fixture) {
  if (!configure_fractional_output(fixture)) {
    return false;
  }
  struct wlr_buffer* source = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_render_pass* pass =
      source != NULL ? wlr_renderer_begin_buffer_pass(fixture->renderer, source, NULL) : NULL;
  if (!check(pass != NULL, "fractional occlusion source")) {
    wlr_buffer_drop(source);
    return false;
  }
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = {0, 0, TEST_WIDTH, TEST_HEIGHT},
          .color = {.r = 1, .a = 1},
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );
  bool ok = check(wlr_render_pass_submit(pass), "fractional occlusion source renders");
  const struct occlusion_case {
    int radius;
    double offset, scale;
    bool has_middle;
  } cases[] = {
      // Wide arcs show the background through their corners.
      {4, 1, 0.2, false},
      {4, 0.3, 0.19, false},
      {5, 0.7, 0.18, false},
      {1, -0.45, 1.2, false},
      // Narrow ones leave a middle that hides it.
      {1, 0, 0.2, true},
      {1, 0.3, 0.21, true},
  };
  for (size_t i = 0; i < ROUNDED_OCCLUDER_COUNT * sizeof(cases) / sizeof(cases[0]); ++i) {
    const enum rounded_occluder kind = i % ROUNDED_OCCLUDER_COUNT;
    const struct occlusion_case* c = &cases[i / ROUNDED_OCCLUDER_COUNT];
    uint8_t reference[TEST_HEIGHT][TEST_WIDTH][4] = {0};
    for (int visibility = 0; visibility < 2; ++visibility) {
      struct wlr_scene* scene = wlr_scene_create();
      struct wlr_swapchain* swapchain = create_swapchain(fixture);
      if (!check(scene != NULL && swapchain != NULL, "fractional occlusion scene and swapchain")) {
        if (scene != NULL) {
          wlr_scene_node_destroy(&scene->tree.node);
        }
        wlr_swapchain_destroy(swapchain);
        wlr_buffer_drop(source);
        return false;
      }
      scene->calculate_visibility = visibility;
      struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
      const float green[] = {0, 1, 0, 1};
      struct wlr_scene_rect* background = wlr_scene_rect_create(&scene->tree, 12, 12, green);
      struct wlr_scene_node* node = create_rounded_occluder(scene, kind, source, c->radius);
      wlr_scene_node_set_position(node, 1, 1);
      ok &= wlr_scene_node_set_fractional_transform(node, c->offset, c->offset, c->scale, c->scale);
      struct wlr_output_state state;
      struct wlr_buffer* rendered = render_frame(output, swapchain, &state);
      ok &= check(rendered != NULL, "fractional rounded frame renders");
      if (visibility == 1 && c->has_middle) {
        ok &= check(
            !pixman_region32_contains_point(&background->node.visible, 5, 5, NULL),
            "a scaled rounded node hides the background under its middle"
        );
        ok &= check(
            pixman_region32_contains_point(&background->node.visible, 8, 8, NULL),
            "a scaled rounded node leaves the background under its far corner visible"
        );
      }
      if (rendered != NULL) {
        for (int y = 0; y < TEST_HEIGHT; ++y) {
          for (int x = 0; x < TEST_WIDTH; ++x) {
            uint8_t pixel[4];
            if (!fixture_read_display_pixel(fixture, rendered, x, y, pixel)) {
              ok = false;
              continue;
            }
            if (visibility == 0) {
              memcpy(reference[y][x], pixel, sizeof(pixel));
            } else {
              ok &=
                  check(memcmp(pixel, reference[y][x], sizeof(pixel)) == 0, "occlusion preserves rounded backgrounds");
            }
          }
        }
        wlr_buffer_unlock(rendered);
      }
      wlr_output_state_finish(&state);
      wlr_scene_node_destroy(&scene->tree.node);
      wlr_swapchain_destroy(swapchain);
    }
  }
  wlr_buffer_drop(source);
  return ok;
}

// A red/blue boundary at one quarter of the source stays at the same screen
// point while the window zooms around it. Integer coverage changes must not
// move the sampled boundary, including near 1:1 and on a rotated output.
static bool test_continuous_sampling(struct fixture* fixture) {
  struct wlr_buffer* source = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, TEST_WIDTH, TEST_HEIGHT);
  if (!check(source != NULL, "sampling source buffer")) {
    return false;
  }
  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(fixture->renderer, source, NULL);
  if (!check(pass != NULL, "sampling source pass")) {
    wlr_buffer_drop(source);
    return false;
  }
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = {0, 0, TEST_WIDTH, TEST_HEIGHT},
          .color = {.b = 1, .a = 1},
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = {0, 0, TEST_WIDTH / 4, TEST_HEIGHT},
          .color = {.r = 1, .a = 1},
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );
  if (!check(wlr_render_pass_submit(pass), "sampling source renders")) {
    wlr_buffer_drop(source);
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  if (!check(scene != NULL && swapchain != NULL, "sampling scene and swapchain")) {
    if (scene != NULL) {
      wlr_scene_node_destroy(&scene->tree.node);
    }
    wlr_swapchain_destroy(swapchain);
    wlr_buffer_drop(source);
    return false;
  }
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  struct wlr_scene_buffer* buffer = wlr_scene_buffer_create(&scene->tree, source);
  if (!check(output != NULL && buffer != NULL, "sampling output and scene buffer")) {
    wlr_swapchain_destroy(swapchain);
    wlr_scene_node_destroy(&scene->tree.node);
    wlr_buffer_drop(source);
    return false;
  }
  wlr_scene_output_set_position(output, 100, -20);
  wlr_scene_node_set_position(&buffer->node, 102, -18);
  wlr_scene_buffer_set_dest_size(buffer, 8, 8);
  wlr_scene_buffer_set_filter_mode(buffer, WLR_SCALE_FILTER_BILINEAR);
  const double widths[] = {10.2, 10.8, 11.2, 10.8, 15.2, 15.8, 16.0};
  bool ok = true;
  for (int rotated = 0; rotated < 2; ++rotated) {
    const enum wl_output_transform transform = rotated ? WL_OUTPUT_TRANSFORM_90 : WL_OUTPUT_TRANSFORM_NORMAL;
    struct wlr_output_state output_state;
    wlr_output_state_init(&output_state);
    wlr_output_state_set_scale(&output_state, 1.5f);
    wlr_output_state_set_transform(&output_state, transform);
    ok &= check(wlr_output_commit_state(fixture->output, &output_state), "sampling output configuration commits");
    wlr_output_state_finish(&output_state);
    struct wlr_box probe = {5, 6, 1, 1};
    wlr_box_transform(&probe, &probe, wlr_output_transform_invert(transform), TEST_WIDTH, TEST_HEIGHT);
    for (int continuous = 0; continuous < 2; ++continuous) {
      wlr_scene_buffer_set_continuous_sampling(buffer, continuous);
      uint8_t reference[4] = {0};
      int largest_change = 0;
      for (size_t i = 0; i < sizeof(widths) / sizeof(widths[0]); ++i) {
        const double left = 5.5 - widths[i] / 4.0;
        ok &= wlr_scene_node_set_fractional_transform(&buffer->node, left / 1.5 - 2.0, 0, widths[i] / 12.0, 1);
        struct wlr_output_state state;
        struct wlr_buffer* rendered = render_frame(output, swapchain, &state);
        ok &= check(rendered != NULL, "sampling frame renders");
        uint8_t pixel[4];
        if (rendered != NULL) {
          const bool read = fixture_read_display_pixel(fixture, rendered, probe.x, probe.y, pixel);
          ok &= read;
          if (read) {
            if (i == 0) {
              memcpy(reference, pixel, sizeof(reference));
              ok &= check(pixel[0] > 20 && pixel[2] > 20, "probe samples the red/blue boundary");
            }
            for (int channel = 0; channel < 3; ++channel) {
              const int change = abs((int)pixel[channel] - reference[channel]);
              if (change > largest_change) {
                largest_change = change;
              }
            }
          }
          wlr_buffer_unlock(rendered);
        }
        wlr_output_state_finish(&state);
      }
      ok &= check(
          continuous ? largest_change <= 3 : largest_change > 10,
          continuous ? "continuous sampling holds the detail still" : "raster-box sampling reproduces the detail wobble"
      );
    }
    // Crop entirely to blue, leaving red immediately outside the integer crop.
    // The first fragment is just inside the continuous edge and must not blend red.
    wlr_scene_buffer_set_source_box(buffer, &(struct wlr_fbox){TEST_WIDTH / 4, 0, TEST_WIDTH / 2, TEST_HEIGHT});
    wlr_scene_buffer_set_continuous_sampling(buffer, true);
    ok &= wlr_scene_node_set_fractional_transform(&buffer->node, 0.49 / 1.5, 0, 0.5, 1);
    struct wlr_output_state state;
    struct wlr_buffer* rendered = render_frame(output, swapchain, &state);
    ok &= check(rendered != NULL, "fractional crop frame renders");
    if (rendered != NULL) {
      struct wlr_box edge = {3, 6, 1, 1};
      wlr_box_transform(&edge, &edge, wlr_output_transform_invert(transform), TEST_WIDTH, TEST_HEIGHT);
      uint8_t pixel[4];
      ok &= fixture_read_display_pixel(fixture, rendered, edge.x, edge.y, pixel)
          && check(pixel[0] > 250 && pixel[2] < 5, "continuous sampling excludes the cropped-out neighbor");
      wlr_buffer_unlock(rendered);
    }
    wlr_output_state_finish(&state);
    wlr_scene_buffer_set_source_box(buffer, NULL);
  }
  wlr_swapchain_destroy(swapchain);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_buffer_drop(source);
  return ok;
}

// Two vertically stacked composite windows (buffer + corner_radius = 10 +
// border inner_width = 1, gap = 0) over a bright magenta wallpaper at
// scale = 1.25, swept vertically across [0, 1] physical pixels including
// dy = 0.0. Neither window's interior border/content seam may leak magenta.
static bool test_composite_window_slide(struct fixture* fixture) {
  const int W = 128;
  const int H = 128;
  const struct wlr_drm_format* fmt = get_render_format(fixture, DRM_FORMAT_ARGB8888);
  struct wlr_output* out = wlr_headless_add_output(fixture->backend, W, H);
  struct wlr_swapchain* swapchain = fmt != NULL ? wlr_swapchain_create(fixture->allocator, W, H, fmt) : NULL;
  struct wlr_buffer* source = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, 64, 40);
  if (!check(out != NULL && swapchain != NULL && source != NULL, "composite slide output and source")) {
    if (swapchain != NULL) {
      wlr_swapchain_destroy(swapchain);
    }
    if (out != NULL) {
      wlr_output_destroy(out);
    }
    if (source != NULL) {
      wlr_buffer_drop(source);
    }
    return false;
  }
  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(fixture->renderer, source, NULL);
  if (!check(pass != NULL, "composite slide source pass")) {
    wlr_swapchain_destroy(swapchain);
    wlr_output_destroy(out);
    wlr_buffer_drop(source);
    return false;
  }
  // Solid dark blue interior (R=0) so any magenta wallpaper leak is unmistakable.
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = {0, 0, 64, 40},
          .color = {.r = 0.0f, .g = 0.15f, .b = 0.35f, .a = 1.0f},
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );
  if (!check(wlr_render_pass_submit(pass), "composite slide source renders")) {
    wlr_swapchain_destroy(swapchain);
    wlr_output_destroy(out);
    wlr_buffer_drop(source);
    return false;
  }

  wlr_output_init_render(out, fixture->allocator, fixture->renderer);
  struct wlr_output_state output_state;
  wlr_output_state_init(&output_state);
  wlr_output_state_set_enabled(&output_state, true);
  wlr_output_state_set_scale(&output_state, 1.25f);
  bool ok = check(wlr_output_commit_state(out, &output_state), "composite slide output commits");
  wlr_output_state_finish(&output_state);

  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, out);
  const float magenta[4] = {1.0f, 0.0f, 1.0f, 1.0f};
  const float border_color[4] = {0.0f, 0.25f, 0.3f, 1.0f};
  const float zero_color[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  wlr_scene_rect_create(&scene->tree, 128, 128, magenta);

  struct wlr_scene_tree* slide = wlr_scene_tree_create(&scene->tree);
  // Two vertically stacked 64x40 logical windows at x=16, y=10 and y=50 (gap = 0),
  // with inner border width = 1 and corner_radius = 10.
  const int win_x = 16;
  const int win_w = 64;
  const int win_h = 40;
  const int bw = 1;
  const int extent = bw + 1;
  const int radius = 10;
  const int ys[2] = {10, 50};
  for (int i = 0; i < 2; ++i) {
    struct wlr_scene_tree* win = wlr_scene_tree_create(slide);
    wlr_scene_node_set_position(&win->node, win_x, ys[i]);
    struct wlr_scene_buffer* buf = wlr_scene_buffer_create(win, source);
    wlr_scene_buffer_set_dest_size(buf, win_w, win_h);
    wlr_scene_buffer_set_corner_radius(buf, radius - bw);
    wlr_scene_buffer_set_filter_mode(buf, WLR_SCALE_FILTER_BILINEAR);
    struct wlr_scene_border* border = wlr_scene_border_create(win, border_color, zero_color);
    wlr_scene_node_set_position(&border->node, -extent, -extent);
    wlr_scene_border_set_geometry(
        border, win_w + 2 * extent, win_h + 2 * extent, bw, 0,
        (struct clipped_region){
            .area = {extent, extent, win_w, win_h},
            .corners = corner_radii_all(radius - bw),
        },
        corner_radii_all(radius), corner_radii_all(radius)
    );
  }

  uint8_t* pixels = calloc((size_t)W * H * 4, 1);
  ok &= check(pixels != NULL, "composite slide pixel readback buffer");
  const int steps = 20;
  int max_leak_count = 0;
  double worst_dy = 0.0;
  for (int s = 0; s <= steps && ok; ++s) {
    // Sweep vertical slide across [0, 1] physical pixels (including dy = 0.0).
    const double dy_phys = (double)s / steps;
    const double dy_logical = dy_phys / 1.25;
    const int ty = round(dy_logical * 1.25);
    ok &= wlr_scene_node_set_fractional_translation(&slide->node, 0.0, dy_logical);
    struct wlr_output_state state;
    struct wlr_buffer* rendered = render_frame(scene_output, swapchain, &state);
    ok &= check(rendered != NULL, "composite slide frame renders");
    if (rendered != NULL && read_buffer(fixture, rendered, DRM_FORMAT_ARGB8888, (uint32_t)W * 4, pixels)) {
      int leak_count = 0;
      for (int i = 0; i < 2; ++i) {
        // Sample the middle horizontal span (away from rounded corners) across the
        // full interior height of each window where only blue content or border belongs.
        const int x0 = (int)ceil((win_x + radius + 2) * 1.25);
        const int x1 = (int)floor((win_x + win_w - radius - 2) * 1.25);
        const int y0 = (int)round(ys[i] * 1.25) + ty;
        const int y1 = (int)round((ys[i] + win_h) * 1.25) + ty;
        for (int y = y0; y < y1; ++y) {
          for (int x = x0; x < x1; ++x) {
            const uint8_t* p = pixels + ((size_t)y * W + x) * 4; // BGRA
            // Interior and border have R=0, so even a 25% magenta leak raises R > 20.
            if (p[2] > 20) {
              leak_count++;
            }
          }
        }
      }
      if (leak_count > max_leak_count) {
        max_leak_count = leak_count;
        worst_dy = dy_phys;
      }
      wlr_buffer_unlock(rendered);
    } else if (rendered != NULL) {
      wlr_buffer_unlock(rendered);
      ok = false;
    }
    wlr_output_state_finish(&state);
  }
  if (max_leak_count > 0) {
    fprintf(
        stderr, "  composite slide leaked up to %d magenta pixels (worst dy=%.3f phys px)\n", max_leak_count, worst_dy
    );
  }
  ok &= check(max_leak_count == 0, "composite window slide leaks zero wallpaper pixels at inner seams");
  free(pixels);
  wlr_swapchain_destroy(swapchain);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_output_destroy(out);
  wlr_buffer_drop(source);
  return ok;
}

// Verify continuous border sampling keeps sub-pixel edge positions smooth and
// supports fractional inner_width (e.g. zoom = 0.5, scale = 1.25 -> 0.625 px).
static bool test_continuous_border(struct fixture* fixture) {
  const int W = 64;
  const int H = 64;
  const struct wlr_drm_format* fmt = get_render_format(fixture, DRM_FORMAT_ARGB8888);
  struct wlr_output* out = wlr_headless_add_output(fixture->backend, W, H);
  struct wlr_swapchain* swapchain = fmt != NULL ? wlr_swapchain_create(fixture->allocator, W, H, fmt) : NULL;
  if (!check(out != NULL && swapchain != NULL, "continuous border output and swapchain")) {
    if (swapchain != NULL) {
      wlr_swapchain_destroy(swapchain);
    }
    if (out != NULL) {
      wlr_output_destroy(out);
    }
    return false;
  }
  wlr_output_init_render(out, fixture->allocator, fixture->renderer);
  struct wlr_output_state output_state;
  wlr_output_state_init(&output_state);
  wlr_output_state_set_enabled(&output_state, true);
  wlr_output_state_set_scale(&output_state, 1.25f);
  bool ok = check(wlr_output_commit_state(out, &output_state), "continuous border output commits");
  wlr_output_state_finish(&output_state);

  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, out);
  const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
  const float white[4] = {1.0f, 1.0f, 1.0f, 1.0f};
  const float zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  wlr_scene_rect_create(&scene->tree, W, H, black);

  // Overview-like zoomed border: border_width = 1, zoom = 0.5 -> float inner_width = 0.5.
  struct wlr_scene_border* border = wlr_scene_border_create(&scene->tree, white, zero);
  wlr_scene_border_set_continuous_sampling(border, true);
  wlr_scene_node_set_position(&border->node, 8, 8);
  wlr_scene_border_set_geometry(
      border, 32, 32, 0.5f, 0.0f, (struct clipped_region){.area = {2, 2, 28, 28}}, (struct fx_corner_radii){0},
      (struct fx_corner_radii){0}
  );
  uint8_t* pixels = calloc((size_t)W * H * 4, 1);
  ok &= check(pixels != NULL, "continuous border pixel buffer");

  // Sum the top-edge luminance across a vertical column (x = 30) while sliding
  // by 0.25 physical px; total integrated coverage stays close to 0.5 * 1.25 = 0.625 px.
  double min_cov = 100.0;
  double max_cov = 0.0;
  for (int s = 0; s <= 4 && ok; ++s) {
    const double dy = (s * 0.25) / 1.25;
    ok &= wlr_scene_node_set_fractional_transform(&border->node, 0.0, dy, 1.0, 1.0);
    struct wlr_output_state state;
    struct wlr_buffer* rendered = render_frame(scene_output, swapchain, &state);
    ok &= check(rendered != NULL, "continuous border frame renders");
    if (rendered != NULL && read_buffer(fixture, rendered, DRM_FORMAT_ARGB8888, (uint32_t)W * 4, pixels)) {
      double cov = 0.0;
      for (int y = 9; y <= 16; ++y) {
        cov += pixels[((size_t)y * W + 30) * 4 + 2] / 255.0;
      }
      if (cov < min_cov) {
        min_cov = cov;
      }
      if (cov > max_cov) {
        max_cov = cov;
      }
      wlr_buffer_unlock(rendered);
    } else if (rendered != NULL) {
      wlr_buffer_unlock(rendered);
      ok = false;
    }
    wlr_output_state_finish(&state);
  }
  ok &= check(
      min_cov > 0.35 && max_cov < 0.95, "float inner_width 0.5 at scale 1.25 renders thinner than an integer 1px border"
  );
  free(pixels);
  wlr_swapchain_destroy(swapchain);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_output_destroy(out);
  return ok;
}

// One whole-damage frame per swapchain buffer, so the next frame carries only its own damage.
static bool warm_up(struct wlr_scene_output* scene_output, struct wlr_swapchain* swapchain) {
  bool ok = true;
  for (int i = 0; i < 4; i++) {
    scene_output_damage_whole(scene_output);
    struct wlr_output_state state;
    struct wlr_buffer* buffer = render_frame(scene_output, swapchain, &state);
    ok &= buffer != NULL;
    if (buffer != NULL) {
      wlr_buffer_unlock(buffer);
    }
    wlr_output_state_finish(&state);
  }
  return check(ok, "warm-up frames render");
}

// Renders one frame and checks its commit damage extents against (x1,y1)-(x2,y2), x2/y2 exclusive.
static bool frame_damage_is(
    struct wlr_scene_output* scene_output, struct wlr_swapchain* swapchain, int x1, int y1, int x2, int y2,
    const char* message
) {
  struct wlr_output_state state;
  struct wlr_buffer* buffer = render_frame(scene_output, swapchain, &state);
  const pixman_box32_t* extents = pixman_region32_extents(&state.damage);
  bool ok = buffer != NULL
      && (state.committed & WLR_OUTPUT_STATE_DAMAGE)
      && extents->x1 == x1
      && extents->y1 == y1
      && extents->x2 == x2
      && extents->y2 == y2;
  if (!ok) {
    fprintf(
        stderr, "  damage (%d,%d)-(%d,%d), expected (%d,%d)-(%d,%d)\n", extents->x1, extents->y1, extents->x2,
        extents->y2, x1, y1, x2, y2
    );
  }
  if (buffer != NULL) {
    wlr_buffer_unlock(buffer);
  }
  wlr_output_state_finish(&state);
  return check(ok, message);
}

static const char kGainSource[] = "uniform float gain;\nvec4 window(vec2 uv) { return umbriel_sample(uv) * gain; }";

// A persistent parameter change damages only its own node's box.
static bool test_damage_confinement(struct fixture* fixture) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct fx_effect_shader* shader = fx_effect_shader_create(fixture->renderer, FX_EFFECT_WINDOW, kGainSource, "gain");
  if (!check(swapchain != NULL && shader != NULL, "swapchain and gain program")) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(shader);
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float white[4] = {1, 1, 1, 1};
  struct wlr_scene_rect* rect = wlr_scene_rect_create(&scene->tree, 6, 6, white);
  wlr_scene_node_set_position(&rect->node, 5, 5);
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  struct fx_uniform* gain = fx_parameters_add_uniform(&parameters, "gain", FX_UNIFORM_FLOAT, 1);
  gain->floats[0] = 1.0f;
  wlr_scene_node_set_animation(&rect->node, FX_SLOT_WINDOW, shader, &parameters);
  bool ok = warm_up(scene_output, swapchain);
  gain->floats[0] = 0.5f;
  wlr_scene_node_set_animation(&rect->node, FX_SLOT_WINDOW, shader, &parameters);
  ok &= frame_damage_is(scene_output, swapchain, 5, 5, 11, 11, "a uniform change damages only the effect box");
  fx_effect_shader_unref(shader);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

// Damage touching a persistent effect box grows to the whole box, and on to
// every box the grown damage touches.
static bool test_whole_box_invalidation(struct fixture* fixture) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct fx_effect_shader* shader = fx_effect_shader_create(fixture->renderer, FX_EFFECT_WINDOW, kGainSource, "gain");
  if (!check(swapchain != NULL && shader != NULL, "swapchain and gain program")) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(shader);
    return false;
  }
  const float white[4] = {1, 1, 1, 1}, red[4] = {1, 0, 0, 1};
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  struct fx_uniform* gain = fx_parameters_add_uniform(&parameters, "gain", FX_UNIFORM_FLOAT, 1);
  gain->floats[0] = 1.0f;

  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  struct wlr_scene_rect* rect = wlr_scene_rect_create(&scene->tree, 6, 6, white);
  wlr_scene_node_set_position(&rect->node, 5, 5);
  struct wlr_scene_rect* marker = wlr_scene_rect_create(&scene->tree, 1, 1, red);
  wlr_scene_node_set_position(&marker->node, 6, 6);
  wlr_scene_node_set_animation(&rect->node, FX_SLOT_WINDOW, shader, &parameters);
  bool ok = warm_up(scene_output, swapchain);
  wlr_scene_node_set_position(&marker->node, 7, 7);
  ok &= frame_damage_is(scene_output, swapchain, 5, 5, 11, 11, "damage inside an effect box covers the whole box");
  wlr_scene_node_destroy(&scene->tree.node);

  // A at (2,2) and B at (6,6), both 6x6, overlap at (6,6)-(8,8); the marker at (3,3) is in A only.
  scene = wlr_scene_create();
  scene_output = wlr_scene_output_create(scene, fixture->output);
  struct wlr_scene_rect* a = wlr_scene_rect_create(&scene->tree, 6, 6, white);
  wlr_scene_node_set_position(&a->node, 2, 2);
  struct wlr_scene_rect* b = wlr_scene_rect_create(&scene->tree, 6, 6, white);
  wlr_scene_node_set_position(&b->node, 6, 6);
  marker = wlr_scene_rect_create(&scene->tree, 1, 1, red);
  wlr_scene_node_set_position(&marker->node, 3, 3);
  wlr_scene_node_set_animation(&a->node, FX_SLOT_WINDOW, shader, &parameters);
  wlr_scene_node_set_animation(&b->node, FX_SLOT_WINDOW, shader, &parameters);
  ok &= warm_up(scene_output, swapchain);
  const float green[4] = {0, 1, 0, 1};
  wlr_scene_rect_set_color(marker, green);
  ok &= frame_damage_is(scene_output, swapchain, 2, 2, 12, 12, "damage in A grows through A to the overlapping B");
  wlr_scene_node_destroy(&scene->tree.node);
  fx_effect_shader_unref(shader);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

enum { KEPT_BLUE = 0, KEPT_GREEN = 1, KEPT_RED = 2, KEPT_WHITE = 3 };

struct kept_probe {
  int x, y;
  int channel; // BGRA byte that must be lit; the other color bytes must be dark
  const char* message;
};

// Renders a frame, checks its commit damage extents against (x1,y1)-(x2,y2),
// x2/y2 exclusive, then checks each probe's color.
static bool kept_frame(
    struct fixture* fixture, struct wlr_scene_output* scene_output, struct wlr_swapchain* swapchain, int x1, int y1,
    int x2, int y2, const char* message, const struct kept_probe* probes, size_t count
) {
  struct wlr_output_state state;
  struct wlr_buffer* buffer = render_frame(scene_output, swapchain, &state);
  const pixman_box32_t* extents = pixman_region32_extents(&state.damage);
  bool ok = check(buffer != NULL, "frame renders");
  if (x2 > x1) {
    const bool matches = buffer != NULL
        && (state.committed & WLR_OUTPUT_STATE_DAMAGE)
        && extents->x1 == x1
        && extents->y1 == y1
        && extents->x2 == x2
        && extents->y2 == y2;
    if (!matches) {
      fprintf(
          stderr, "  damage (%d,%d)-(%d,%d), expected (%d,%d)-(%d,%d)\n", extents->x1, extents->y1, extents->x2,
          extents->y2, x1, y1, x2, y2
      );
    }
    ok &= check(matches, message);
  }
  for (size_t i = 0; buffer != NULL && i < count; i++) {
    uint8_t pixel[4];
    bool lit = fixture_read_pixel(fixture, buffer, probes[i].x, probes[i].y, pixel);
    const bool read = lit;
    for (int channel = 0; lit && channel < 3; channel++) {
      const bool wanted = probes[i].channel == KEPT_WHITE || channel == probes[i].channel;
      lit = wanted ? pixel[channel] > 250 : pixel[channel] < 5;
    }
    if (read && !lit) {
      fprintf(stderr, "  (%d,%d) BGRA %u %u %u %u\n", probes[i].x, probes[i].y, pixel[0], pixel[1], pixel[2], pixel[3]);
    }
    ok &= check(lit, probes[i].message);
  }
  if (buffer != NULL) {
    wlr_buffer_unlock(buffer);
  }
  wlr_output_state_finish(&state);
  return ok;
}

// Renders a frame and returns the pixel at (x, y) through `out` (B, G, R, A).
static bool kept_frame_pixel(
    struct fixture* fixture, struct wlr_scene_output* scene_output, struct wlr_swapchain* swapchain, int x, int y,
    uint8_t out[4]
) {
  struct wlr_output_state state;
  struct wlr_buffer* buffer = render_frame(scene_output, swapchain, &state);
  const bool read = buffer != NULL && fixture_read_pixel(fixture, buffer, x, y, out);
  if (buffer != NULL) {
    wlr_buffer_unlock(buffer);
  }
  wlr_output_state_finish(&state);
  return check(read, "frame renders and reads back");
}

// A window shadow cast through a border effect captures the whole window
// even when the frame's damage reaches only a pixel of a kept result: the
// shadow under the margin matches a full repaint.
static bool kept_border_effect_shadow(struct fixture* fixture, struct fx_effect_shader* program) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  if (!check(swapchain != NULL, "shadow swapchain")) {
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1}, red[4] = {1, 0, 0, 1}, blue[4] = {0, 0, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  // A pixel under the margin and the shadow, one pixel left of the window.
  struct wlr_scene_rect* dot = wlr_scene_rect_create(&scene->tree, 1, 1, black);
  wlr_scene_node_set_position(&dot->node, 4, 8);
  // A 6x6 window at (5,5): opaque content inside a 1 px border tree whose margin draws nothing.
  struct wlr_scene_tree* window = wlr_scene_tree_create(&scene->tree);
  wlr_scene_node_set_position(&window->node, 5, 5);
  wlr_scene_rect_create(window, 6, 6, white);
  struct wlr_scene_tree* tree = wlr_scene_tree_create(window);
  struct wlr_scene_border* border = wlr_scene_border_create(tree, white, white);
  wlr_scene_border_set_geometry(
      border, 6, 6, 1, 0, (struct clipped_region){.area = {1, 1, 4, 4}}, (struct fx_corner_radii){0},
      (struct fx_corner_radii){0}
  );
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1, .expand = 2};
  fx_parameters_add_uniform(&parameters, "margin", FX_UNIFORM_FLOAT, 1)->floats[0] = 0;
  wlr_scene_node_set_animation(&tree->node, FX_SLOT_BORDER_EFFECT, program, &parameters);
  // The window's shadow, 2 px around it, cast from what the window draws.
  struct wlr_scene_shadow* shadow = wlr_scene_shadow_create(&scene->tree, 10, 10, 0, 2, blue);
  wlr_scene_node_set_position(&shadow->node, 3, 3);
  wlr_scene_shadow_set_clipped_region(shadow, (struct clipped_region){.area = {2, 2, 6, 6}});
  wlr_scene_node_place_below(&shadow->node, &window->node);
  wlr_scene_shadow_set_animation_source(shadow, &window->node, blue);
  bool ok = warm_up(scene_output, swapchain);

  wlr_scene_rect_set_color(dot, red);
  uint8_t partial[4], full[4];
  ok &= kept_frame_pixel(fixture, scene_output, swapchain, 4, 8, partial);
  scene_output_damage_whole(scene_output);
  ok &= kept_frame_pixel(fixture, scene_output, swapchain, 4, 8, full);
  bool same = true;
  for (int channel = 0; channel < 4; channel++) {
    same &= abs(partial[channel] - full[channel]) <= 2;
  }
  if (!same) {
    fprintf(
        stderr, "  (4,8) BGRA %u %u %u %u, full repaint %u %u %u %u\n", partial[0], partial[1], partial[2], partial[3],
        full[0], full[1], full[2], full[3]
    );
  }
  ok &= check(same && full[0] > 5, "a shadow cast through a kept result matches a full repaint");

  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

// A window effect casts the window's shadow. A shape-preserving border effect
// is left out of it, also when only its kept result is drawn.
static bool shape_preserving_border_shadow(struct fixture* fixture, struct fx_effect_shader* program) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct fx_effect_shader* identity = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, "vec4 window(vec2 uv) { return umbriel_sample(uv); }", "identity-window"
  );
  if (!check(swapchain != NULL && identity != NULL, "shadow swapchain and window program")) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(identity);
    return false;
  }
  fx_effect_shader_set_shape_preserving(program, true);
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1}, red[4] = {1, 0, 0, 1}, blue[4] = {0, 0, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  // Under the shadow, one pixel left of the border effect's margin.
  struct wlr_scene_rect* dot = wlr_scene_rect_create(&scene->tree, 1, 1, black);
  wlr_scene_node_set_position(&dot->node, 2, 8);
  // A 6x6 window at (5,5): content inside a 1 px border tree with an opaque 2 px margin.
  struct wlr_scene_tree* window = wlr_scene_tree_create(&scene->tree);
  wlr_scene_node_set_position(&window->node, 5, 5);
  struct wlr_scene_rect* content = wlr_scene_rect_create(window, 6, 6, white);
  const struct fx_animation_parameters window_parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  wlr_scene_node_set_animation(&content->node, FX_SLOT_WINDOW, identity, &window_parameters);
  struct wlr_scene_tree* tree = wlr_scene_tree_create(window);
  struct wlr_scene_border* border = wlr_scene_border_create(tree, white, white);
  wlr_scene_border_set_geometry(
      border, 6, 6, 1, 0, (struct clipped_region){.area = {1, 1, 4, 4}}, (struct fx_corner_radii){0},
      (struct fx_corner_radii){0}
  );
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1, .expand = 2};
  fx_parameters_add_uniform(&parameters, "margin", FX_UNIFORM_FLOAT, 1)->floats[0] = 1;
  wlr_scene_node_set_animation(&tree->node, FX_SLOT_BORDER_EFFECT, program, &parameters);
  // The window's shadow, 4 px around it.
  struct wlr_scene_shadow* shadow = wlr_scene_shadow_create(&scene->tree, 14, 14, 0, 4, blue);
  wlr_scene_node_set_position(&shadow->node, 1, 1);
  wlr_scene_shadow_set_clipped_region(shadow, (struct clipped_region){.area = {4, 4, 6, 6}});
  wlr_scene_node_place_below(&shadow->node, &window->node);
  wlr_scene_shadow_set_animation_source(shadow, &window->node, blue);

  uint8_t first[4], kept[4], plain[4];
  bool ok = kept_frame_pixel(fixture, scene_output, swapchain, 2, 8, first);
  ok &= warm_up(scene_output, swapchain);
  wlr_scene_rect_set_color(dot, red);
  wlr_scene_rect_set_color(dot, black);
  ok &= kept_frame_pixel(fixture, scene_output, swapchain, 2, 8, kept);
  wlr_scene_node_set_animation(&tree->node, FX_SLOT_BORDER_EFFECT, NULL, NULL);
  scene_output_damage_whole(scene_output);
  ok &= kept_frame_pixel(fixture, scene_output, swapchain, 2, 8, plain);
  if (abs(first[0] - plain[0]) > 2 || abs(kept[0] - plain[0]) > 2) {
    fprintf(stderr, "  (2,8) blue first %u, kept %u, without the effect %u\n", first[0], kept[0], plain[0]);
  }
  ok &= check(plain[0] > 5, "a window effect casts a shadow");
  ok &= check(abs(first[0] - plain[0]) <= 2, "a cast shadow leaves out a shape-preserving border effect");
  ok &= check(abs(kept[0] - plain[0]) <= 2, "a cast shadow leaves out its kept result");

  fx_effect_shader_set_shape_preserving(program, false);
  wlr_scene_node_destroy(&scene->tree.node);
  fx_effect_shader_unref(identity);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

// Reads the green level of every pixel of a white window at (4,4)-(12,12) with a black shadow on a white scene, so
// anything below 255 is shadow showing. `program` casts the shadow from what the window draws; NULL keeps the
// analytic one. `border_width` is the width of the border of `border_alpha` around content of `content_alpha`.
static bool shadow_levels(
    struct fixture* fixture, struct fx_effect_shader* program, int radius, int border_width, float border_alpha,
    float content_alpha, uint8_t levels[TEST_HEIGHT][TEST_WIDTH]
) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  if (!check(swapchain != NULL, "shadow swapchain")) {
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float white[4] = {1, 1, 1, 1}, black[4] = {0, 0, 0, 1};
  const float content[4] = {content_alpha, content_alpha, content_alpha, content_alpha};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, white);
  struct wlr_scene_shadow* shadow = wlr_scene_shadow_create(&scene->tree, 12, 12, radius, 2, black);
  wlr_scene_node_set_position(&shadow->node, 2, 2);
  wlr_scene_shadow_set_clipped_region(
      shadow, (struct clipped_region){.area = {2, 2, 8, 8}, .corners = corner_radii_all(radius)}
  );
  struct wlr_scene_tree* window = wlr_scene_tree_create(&scene->tree);
  wlr_scene_node_set_position(&window->node, 4, 4);
  const int inner_size = 8 - 2 * border_width;
  struct wlr_scene_rect* inner = wlr_scene_rect_create(window, inner_size, inner_size, content);
  wlr_scene_node_set_position(&inner->node, border_width, border_width);
  const int inner_radius = radius > border_width ? radius - border_width : 0;
  wlr_scene_rect_set_corner_radius(inner, inner_radius);
  if (border_width > 0) {
    const float ring[4] = {border_alpha, border_alpha, border_alpha, border_alpha};
    struct wlr_scene_border* border = wlr_scene_border_create(window, ring, ring);
    wlr_scene_border_set_geometry(
        border, 8, 8, border_width, 0,
        (struct clipped_region){
            .area = {border_width, border_width, inner_size, inner_size}, .corners = corner_radii_all(inner_radius)
        },
        corner_radii_all(radius), corner_radii_all(radius)
    );
  }
  if (program != NULL) {
    struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
    wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOWS_IN, program, &parameters);
    wlr_scene_shadow_set_animation_source(shadow, &window->node, black);
  }
  struct wlr_output_state state;
  struct wlr_buffer* buffer = render_frame(scene_output, swapchain, &state);
  bool ok = check(buffer != NULL, "shadow frame renders");
  for (int y = 0; ok && y < TEST_HEIGHT; y++) {
    for (int x = 0; ok && x < TEST_WIDTH; x++) {
      uint8_t pixel[4];
      ok = check(fixture_read_pixel(fixture, buffer, x, y, pixel), "shadow frame reads back");
      levels[y][x] = pixel[1];
    }
  }
  if (buffer != NULL) {
    wlr_buffer_unlock(buffer);
  }
  wlr_output_state_finish(&state);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

// A cast shadow reaches under the antialiased pixels of a rounded corner like the analytic one, instead of leaving
// the background showing through them, and never shows through a pixel the window covers, however translucent its
// border or content.
static bool test_cast_shadow_edge(struct fixture* fixture) {
  struct fx_effect_shader* program = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION, "vec4 animation(vec2 uv) { return umbriel_sample(uv); }", "cast-shadow"
  );
  if (!check(program != NULL, "cast shadow program")) {
    return false;
  }
  uint8_t analytic[TEST_HEIGHT][TEST_WIDTH], cast[TEST_HEIGHT][TEST_WIDTH];
  bool ok = shadow_levels(fixture, NULL, 4, 0, 1, 1, analytic) && shadow_levels(fixture, program, 4, 0, 1, 1, cast);
  int edges = 0;
  for (int y = 4; ok && y < 12; y++) {
    for (int x = 4; ok && x < 12; x++) {
      // The two blurs differ slightly; a missing shadow differs by far more.
      if (abs(cast[y][x] - analytic[y][x]) > 12) {
        fprintf(stderr, "  (%d,%d) cast %u, analytic %u\n", x, y, cast[y][x], analytic[y][x]);
        ok = check(false, "a cast shadow reaches under the antialiased corner");
      }
      edges += analytic[y][x] < 235;
    }
  }
  ok = ok && check(edges >= 4, "the analytic shadow shows under the corners");

  static const struct {
    const char* name;
    int border_width;
    float border_alpha, content_alpha;
  } windows[] = {
      {"translucent content", 0, 1, 0.5F},
      {"translucent content in an opaque border", 1, 1, 0.5F},
      {"opaque content in a translucent border", 1, 0.5F, 1},
  };
  for (size_t i = 0; ok && i < sizeof(windows) / sizeof(windows[0]); i++) {
    for (int radius = 0; ok && radius <= 4; radius += 4) {
      // The analytic shadow shows by the coverage missing from the outline alone, so it tells which pixels are covered.
      ok =
          shadow_levels(fixture, NULL, radius, 0, 1, 1, analytic)
          && shadow_levels(
              fixture, program, radius, windows[i].border_width, windows[i].border_alpha, windows[i].content_alpha, cast
          );
      int corners = 0;
      for (int y = 4; ok && y < 12; y++) {
        for (int x = 4; ok && x < 12; x++) {
          if (analytic[y][x] >= 253 && cast[y][x] < 253) {
            fprintf(stderr, "  %s, radius %d, (%d,%d) level %u\n", windows[i].name, radius, x, y, cast[y][x]);
            ok = check(false, "a cast shadow does not show through a translucent window");
          }
          corners += analytic[y][x] < 235 && cast[y][x] < 235;
        }
      }
      ok = ok && check(cast[8][3] < 235, "the translucent window casts a shadow");
      ok = ok && check(radius == 0 || corners >= 4, "the shadow reaches under a translucent window's corners");
    }
  }
  fx_effect_shader_unref(program);
  return ok;
}

// A border effect whose inputs did not change keeps its last result: damage
// reaching its box repaints only what it touches and draws the kept result
// there. A change to the border, its parameters, its position, or an ancestor
// recomputes the result; the result is kept from the second composite with the
// same inputs, so inputs that change every frame never keep one. A node partly
// outside the output keeps what the output shows of it. With light, a result
// is kept only while the light's pyramid holds its emission. A program reading
// its previous result is never kept.
static bool test_kept_border_effect(struct fixture* fixture) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  // The ring keeps its own color; the expand margin around it turns blue at full `margin`.
  struct fx_effect_shader* program = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_BORDER,
      "uniform float margin;\n"
      "vec4 border(vec2 uv) {\n"
      "  vec4 c = umbriel_sample(uv);\n"
      "  return c.a > 0.5 ? c : vec4(0.0, 0.0, 1.0, 1.0) * margin;\n"
      "}",
      "kept-border"
  );
  struct fx_effect_shader* feedback = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_BORDER,
      "vec4 border(vec2 uv) { return max(umbriel_sample(uv), umbriel_sample_previous(uv) * 0.5); }", "feedback-border"
  );
  if (!check(swapchain != NULL && program != NULL && feedback != NULL, "swapchain and border programs")) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(program);
    fx_effect_shader_unref(feedback);
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1}, red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  // Under the margin at (2,2)-(4,4) and the ring's corner pixel at (4,4).
  struct wlr_scene_rect* neighbour = wlr_scene_rect_create(&scene->tree, 5, 5, green);
  // The client content in the ring's hole, (6,6)-(10,10).
  struct wlr_scene_rect* content = wlr_scene_rect_create(&scene->tree, 4, 4, red);
  wlr_scene_node_set_position(&content->node, 6, 6);
  // Under the top margin of the ring once it reaches past the output, (13,6)-(15,8).
  struct wlr_scene_rect* corner = wlr_scene_rect_create(&scene->tree, 2, 2, black);
  wlr_scene_node_set_position(&corner->node, 13, 6);
  // A view's border tree in a frame tree: an 8x8 ring at (4,4), 2 px wide; drawn box (2,2)-(14,14).
  struct wlr_scene_tree* frame = wlr_scene_tree_create(&scene->tree);
  struct wlr_scene_tree* tree = wlr_scene_tree_create(frame);
  wlr_scene_node_set_position(&tree->node, 4, 4);
  struct wlr_scene_border* border = wlr_scene_border_create(tree, white, white);
  wlr_scene_border_set_geometry(
      border, 8, 8, 2, 0, (struct clipped_region){.area = {2, 2, 4, 4}}, (struct fx_corner_radii){0},
      (struct fx_corner_radii){0}
  );
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1, .expand = 2};
  struct fx_uniform* margin = fx_parameters_add_uniform(&parameters, "margin", FX_UNIFORM_FLOAT, 1);
  margin->floats[0] = 1;
  wlr_scene_node_set_animation(&tree->node, FX_SLOT_BORDER_EFFECT, program, &parameters);
  bool ok = warm_up(scene_output, swapchain);

  wlr_scene_rect_set_color(content, green);
  const struct kept_probe hole[] = {{7, 7, KEPT_GREEN, "the content in the hole is repainted"}};
  ok &= kept_frame(fixture, scene_output, swapchain, 6, 6, 10, 10, "content in the hole damages only itself", hole, 1);

  wlr_scene_rect_set_color(neighbour, red);
  const struct kept_probe kept[] = {
      {1, 1, KEPT_RED, "the neighbour outside the drawn box is repainted"},
      {2, 2, KEPT_BLUE, "the kept result covers the neighbour under the margin"},
      {4, 4, KEPT_WHITE, "the kept result covers the neighbour under the ring"},
  };
  ok &= kept_frame(
      fixture, scene_output, swapchain, 0, 0, 5, 5, "damage reaching a kept result is not grown", kept,
      sizeof(kept) / sizeof(kept[0])
  );

  wlr_scene_border_set_colors(border, red, red);
  const struct kept_probe recolored[] = {{5, 5, KEPT_RED, "a border color change recomputes the ring"}};
  ok &=
      kept_frame(fixture, scene_output, swapchain, 2, 2, 14, 14, "a border change damages the drawn box", recolored, 1);

  wlr_scene_rect_set_color(neighbour, green);
  const struct kept_probe fresh[] = {
      {4, 4, KEPT_RED, "damage after a border change draws the new result"},
      {3, 3, KEPT_BLUE, "the new result keeps its margin"},
  };
  ok &= kept_frame(
      fixture, scene_output, swapchain, 0, 0, 14, 14, "the second composite after a change still grows the damage",
      fresh, sizeof(fresh) / sizeof(fresh[0])
  );
  wlr_scene_rect_set_color(neighbour, red);
  ok &= kept_frame(
      fixture, scene_output, swapchain, 0, 0, 5, 5, "damage reaching the recomputed result is not grown", fresh,
      sizeof(fresh) / sizeof(fresh[0])
  );

  // A parameter change alone, with the node unchanged: the margin turns transparent.
  margin->floats[0] = 0;
  wlr_scene_node_set_animation(&tree->node, FX_SLOT_BORDER_EFFECT, program, &parameters);
  const struct kept_probe faded[] = {{3, 3, KEPT_RED, "a parameter change recomputes the margin"}};
  ok &=
      kept_frame(fixture, scene_output, swapchain, 2, 2, 14, 14, "a parameter change damages the drawn box", faded, 1);
  wlr_scene_rect_set_color(neighbour, green);
  ok &= kept_frame(fixture, scene_output, swapchain, 0, 0, 14, 14, "the parameter change is kept next", NULL, 0);
  wlr_scene_rect_set_color(neighbour, red);
  ok &= kept_frame(
      fixture, scene_output, swapchain, 0, 0, 5, 5, "damage reaching the result of new parameters is not grown", faded,
      1
  );
  margin->floats[0] = 1;
  wlr_scene_node_set_animation(&tree->node, FX_SLOT_BORDER_EFFECT, program, &parameters);
  ok &= warm_up(scene_output, swapchain);

  // Moving the tree moves the drawn box to (3,3)-(15,15) and the ring to (5,5)-(13,13).
  wlr_scene_node_set_position(&tree->node, 5, 5);
  const struct kept_probe moved[] = {
      {11, 8, KEPT_RED, "the moved ring is drawn at its new position"},
      {14, 14, KEPT_BLUE, "the moved margin is drawn at its new position"},
  };
  ok &= kept_frame(fixture, scene_output, swapchain, 0, 0, 0, 0, NULL, moved, sizeof(moved) / sizeof(moved[0]));
  wlr_scene_rect_set_color(neighbour, green);
  ok &= kept_frame(fixture, scene_output, swapchain, 0, 0, 15, 15, "the moved result is kept next", NULL, 0);
  wlr_scene_rect_set_color(neighbour, red);
  const struct kept_probe moved_kept[] = {{4, 4, KEPT_BLUE, "the kept result follows the move"}};
  ok &= kept_frame(
      fixture, scene_output, swapchain, 0, 0, 5, 5, "damage reaching the moved result is not grown", moved_kept, 1
  );

  // An ancestor update that leaves the drawn box where it is still recomputes the result.
  wlr_scene_node_set_position(&frame->node, 1, 1);
  wlr_scene_node_set_position(&tree->node, 4, 4);
  ok &= kept_frame(fixture, scene_output, swapchain, 0, 0, 0, 0, NULL, moved, sizeof(moved) / sizeof(moved[0]));
  wlr_scene_rect_set_color(neighbour, green);
  ok &= kept_frame(fixture, scene_output, swapchain, 0, 0, 15, 15, "an ancestor update recomputes the result", NULL, 0);
  wlr_scene_rect_set_color(neighbour, red);
  ok &= kept_frame(
      fixture, scene_output, swapchain, 0, 0, 5, 5, "damage reaching the result after an ancestor update is not grown",
      moved_kept, 1
  );

  wlr_scene_node_set_animation(&tree->node, FX_SLOT_BORDER_EFFECT, feedback, &parameters);
  ok &= warm_up(scene_output, swapchain);
  wlr_scene_rect_set_color(neighbour, green);
  ok &= kept_frame(
      fixture, scene_output, swapchain, 0, 0, 15, 15, "a program reading its previous result grows the damage", NULL, 0
  );
  wlr_scene_node_set_animation(&tree->node, FX_SLOT_BORDER_EFFECT, program, &parameters);

  // Reaching past the output: ring (9,9)-(17,17), drawn box (7,7)-(19,19), shown up to (16,16).
  wlr_scene_node_set_position(&frame->node, 0, 0);
  wlr_scene_node_set_position(&tree->node, 9, 9);
  ok &= kept_frame(fixture, scene_output, swapchain, 0, 0, 0, 0, NULL, NULL, 0);
  wlr_scene_rect_set_color(corner, red);
  ok &= kept_frame(
      fixture, scene_output, swapchain, 7, 6, 16, 16, "a node reaching past the output grows to what it shows", NULL, 0
  );
  wlr_scene_rect_set_color(corner, green);
  const struct kept_probe outside[] = {
      {14, 7, KEPT_BLUE, "the kept margin of a node past the output is drawn"},
      {13, 6, KEPT_GREEN, "the neighbour above the kept margin is repainted"},
  };
  ok &= kept_frame(
      fixture, scene_output, swapchain, 13, 6, 15, 8, "damage reaching a result kept past the output is not grown",
      outside, sizeof(outside) / sizeof(outside[0])
  );

  // With light, the proxy reaches the whole output and draws the kept emission.
  wlr_scene_set_effect_light_layer(scene, wlr_scene_tree_create(&scene->tree));
  parameters.light = (struct fx_effect_light){.enabled = true, .spread = 3, .intensity = 4, .threshold = 0.1f};
  wlr_scene_node_set_animation(&tree->node, FX_SLOT_BORDER_EFFECT, program, &parameters);
  ok &= warm_up(scene_output, swapchain);
  wlr_scene_rect_set_color(corner, red);
  ok &= kept_frame(
      fixture, scene_output, swapchain, 13, 6, 15, 8, "damage reaching a lit kept result is not grown", NULL, 0
  );
  // A pyramid without the emission, as after a reset, cannot serve the kept result.
  struct scene_light* light = scene_animation_get(&tree->node)->light;
  fx_effect_light_cache_destroy(light->cache);
  light->cache = fx_effect_light_cache_create(fx_get_renderer(fixture->renderer));
  wlr_scene_rect_set_color(corner, green);
  ok &= kept_frame(
      fixture, scene_output, swapchain, 0, 0, 16, 16, "an empty light pyramid recomputes the result", NULL, 0
  );
  wlr_scene_rect_set_color(corner, red);
  ok &= kept_frame(
      fixture, scene_output, swapchain, 13, 6, 15, 8, "the refilled pyramid keeps the result again", NULL, 0
  );

  // A hidden effect keeps no result while another one still shows.
  struct wlr_scene_tree* other = wlr_scene_tree_create(&scene->tree);
  struct wlr_scene_border* other_border = wlr_scene_border_create(other, white, white);
  wlr_scene_border_set_geometry(
      other_border, 4, 4, 1, 0, (struct clipped_region){.area = {1, 1, 2, 2}}, (struct fx_corner_radii){0},
      (struct fx_corner_radii){0}
  );
  wlr_scene_node_set_animation(&other->node, FX_SLOT_BORDER_EFFECT, program, &parameters);
  ok &= warm_up(scene_output, swapchain);
  wlr_scene_rect_set_color(corner, green);
  ok &= kept_frame(fixture, scene_output, swapchain, 0, 0, 0, 0, NULL, NULL, 0);
  const struct fx_animation_history* history = &scene_animation_get(&tree->node)->histories[FX_SLOT_BORDER_EFFECT];
  ok &= check(fx_animation_history_has_results(history, fixture->output), "the drawn effect keeps its result");
  wlr_scene_node_set_enabled(&tree->node, false);
  ok &= kept_frame(fixture, scene_output, swapchain, 0, 0, 0, 0, NULL, NULL, 0);
  ok &= check(!fx_animation_history_has_results(history, fixture->output), "a hidden effect keeps no result");

  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  ok &= kept_border_effect_shadow(fixture, program);
  ok &= shape_preserving_border_shadow(fixture, program);
  fx_effect_shader_unref(program);
  fx_effect_shader_unref(feedback);
  return ok;
}

// A transient slot keeps whole-output damage every frame and never culls what its node covers.
static bool test_transient_policy(struct fixture* fixture) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct fx_effect_shader* identity = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION, "vec4 animation(vec2 uv) { return umbriel_sample(uv); }",
      "transient-identity"
  );
  struct fx_effect_shader* clear = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION, "vec4 animation(vec2 uv) { return umbriel_sample(uv) * 0.0; }",
      "transient-clear"
  );
  bool ok = check(swapchain != NULL && identity != NULL && clear != NULL, "swapchain and transient programs");
  if (!ok) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(identity);
    fx_effect_shader_unref(clear);
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float blue[4] = {0, 0, 1, 1}, red[4] = {1, 0, 0, 1};
  struct wlr_scene_rect* background = wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
  struct wlr_scene_rect* rect = wlr_scene_rect_create(&scene->tree, 8, 8, red);
  wlr_scene_node_set_position(&rect->node, 4, 4);
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1, .transition_id = 1};
  wlr_scene_node_set_animation(&rect->node, FX_SLOT_WINDOWS_IN, identity, &parameters);
  ok &= warm_up(scene_output, swapchain);
  ok &= frame_damage_is(
      scene_output, swapchain, 0, 0, TEST_WIDTH, TEST_HEIGHT,
      "an unchanged frame with a transient slot is damaged whole"
  );
  ok &= check(
      pixman_region32_contains_point(&background->node.visible, 8, 8, NULL),
      "the background under the transient node is not culled"
  );

  // A program that drops its input shows whatever was drawn beneath the node.
  parameters.transition_id = 2;
  wlr_scene_node_set_animation(&rect->node, FX_SLOT_WINDOWS_IN, clear, &parameters);
  struct wlr_output_state state;
  struct wlr_buffer* rendered = render_frame(scene_output, swapchain, &state);
  ok &= check(rendered != NULL, "transient frame renders");
  if (rendered != NULL) {
    uint8_t under[4];
    ok &= fixture_read_pixel(fixture, rendered, 8, 8, under)
        && check(under[0] > 250 && under[2] < 5, "the covered background was drawn into the target");
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  fx_effect_shader_unref(identity);
  fx_effect_shader_unref(clear);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

enum margin_removal { MARGIN_DISABLE, MARGIN_DISABLE_PARENT, MARGIN_DESTROY };

// Disabling or destroying a node damages its drawn box including the expand margin.
static bool test_margin_damage(struct fixture* fixture) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct fx_effect_shader* shader = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION, "vec4 animation(vec2 uv) { return umbriel_sample(uv); }", "margin"
  );
  bool ok = check(swapchain != NULL && shader != NULL, "swapchain and drag program");
  if (!ok) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(shader);
    return false;
  }
  static const char* const kNames[] = {
      [MARGIN_DISABLE] = "disabling the node damages its expand margin",
      [MARGIN_DISABLE_PARENT] = "disabling an ancestor damages a descendant's expand margin",
      [MARGIN_DESTROY] = "destroying the node damages its expand margin",
  };
  for (int removal = MARGIN_DISABLE; removal <= MARGIN_DESTROY; removal++) {
    struct wlr_scene* scene = wlr_scene_create();
    struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
    struct wlr_scene_tree* parent = wlr_scene_tree_create(&scene->tree);
    const float white[4] = {1, 1, 1, 1};
    struct wlr_scene_rect* rect = wlr_scene_rect_create(parent, 6, 6, white);
    wlr_scene_node_set_position(&rect->node, 5, 5);
    struct fx_animation_parameters parameters = {
        .progress = 1, .linear_progress = 1, .direction = 1, .transition_id = 1, .expand = 3
    };
    wlr_scene_node_set_animation(&rect->node, FX_SLOT_DRAG, shader, &parameters);
    ok &= warm_up(scene_output, swapchain);
    // A disabled node's slot is cleared too, so the frame carries no transient whole-output damage.
    switch (removal) {
    case MARGIN_DISABLE:
      wlr_scene_node_set_enabled(&rect->node, false);
      wlr_scene_node_set_animation(&rect->node, FX_SLOT_DRAG, NULL, NULL);
      break;
    case MARGIN_DISABLE_PARENT:
      wlr_scene_node_set_enabled(&parent->node, false);
      wlr_scene_node_set_animation(&rect->node, FX_SLOT_DRAG, NULL, NULL);
      break;
    case MARGIN_DESTROY:
      wlr_scene_node_destroy(&rect->node);
      break;
    }
    ok &= frame_damage_is(scene_output, swapchain, 2, 2, 14, 14, kNames[removal]);
    wlr_scene_node_destroy(&scene->tree.node);
  }
  fx_effect_shader_unref(shader);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

// Moving an ancestor damages the expand margin its descendant drew at the old position.
static bool test_move_margin_damage(struct fixture* fixture) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct fx_effect_shader* shader = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_BORDER, "vec4 border(vec2 uv) { return vec4(1.0); }", "move-margin"
  );
  bool ok = check(swapchain != NULL && shader != NULL, "swapchain and border program");
  if (!ok) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(shader);
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  struct wlr_scene_tree* frame = wlr_scene_tree_create(&scene->tree);
  wlr_scene_node_set_position(&frame->node, 4, 5);
  const float white[4] = {1, 1, 1, 1};
  struct wlr_scene_rect* rect = wlr_scene_rect_create(frame, 6, 6, white);
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1, .expand = 3};
  wlr_scene_node_set_animation(&rect->node, FX_SLOT_BORDER_EFFECT, shader, &parameters);
  ok &= warm_up(scene_output, swapchain);
  // Drawn box (1,2)-(13,14) before the move and (3,2)-(15,14) after it.
  wlr_scene_node_set_position(&frame->node, 6, 5);
  ok &= frame_damage_is(scene_output, swapchain, 1, 2, 15, 14, "moving the parent damages the old and new margins");
  // Only the new effect margin reaches columns 0-2. It must schedule
  // damage even though the node itself gains no visible output pixels.
  umbrielfx_scene_begin_update_batch(scene);
  wlr_scene_node_set_position(&frame->node, -6, 5);
  umbrielfx_scene_end_update_batch(scene);
  ok &= check(
      pixman_region32_contains_point(&scene_output->pending_commit_damage, 1, 8, NULL),
      "a batched move damages the new offscreen effect margin"
  );
  wlr_scene_node_destroy(&scene->tree.node);
  fx_effect_shader_unref(shader);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

// A node wholly outside the output still draws the part of its expand margin that reaches the output, for a
// persistent border effect and a transient drag slot alike. Layout (16x16 output): opaque blue background; a 6x6
// rect at (-6,5) whose margin of 3 reaches columns 0-2.
static bool test_offscreen_margin(struct fixture* fixture) {
  struct fx_effect_shader* border = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_BORDER, "vec4 border(vec2 uv) { return vec4(1.0, 0.0, 0.0, 1.0); }",
      "offscreen-border"
  );
  struct fx_effect_shader* drag = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION, "vec4 animation(vec2 uv) { return vec4(1.0, 0.0, 0.0, 1.0); }",
      "offscreen-drag"
  );
  bool ok = check(border != NULL && drag != NULL, "border and drag programs compile");
  const struct {
    unsigned slot;
    struct fx_effect_shader* shader;
    const char* name;
  } cases[] = {
      {FX_SLOT_BORDER_EFFECT, border, "a border effect margin reaches the output from a node outside it"},
      {FX_SLOT_DRAG, drag, "a drag margin reaches the output from a node outside it"},
  };
  const bool compiled = ok;
  for (size_t i = 0; compiled && i < sizeof(cases) / sizeof(cases[0]); i++) {
    struct wlr_scene* scene = wlr_scene_create();
    struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
    const float blue[4] = {0, 0, 1, 1}, white[4] = {1, 1, 1, 1};
    wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
    struct wlr_scene_rect* rect = wlr_scene_rect_create(&scene->tree, 6, 6, white);
    wlr_scene_node_set_position(&rect->node, -6, 5);
    struct fx_animation_parameters parameters = {
        .progress = 1, .linear_progress = 1, .direction = 1, .transition_id = 1, .expand = 3
    };
    wlr_scene_node_set_animation(&rect->node, cases[i].slot, cases[i].shader, &parameters);
    struct wlr_output_state state;
    struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
    ok &= check(rendered != NULL, "scene renders with a node outside the output");
    if (rendered != NULL) {
      uint8_t margin[4], beyond[4];
      const bool pixels_read =
          fixture_read_pixel(fixture, rendered, 1, 8, margin) && fixture_read_pixel(fixture, rendered, 4, 8, beyond);
      ok &= pixels_read;
      if (pixels_read) {
        ok &= check(margin[2] > 250 && margin[0] < 5, cases[i].name);
        ok &= check(beyond[0] > 250 && beyond[2] < 5, "the margin ends at its expand");
      }
      wlr_buffer_unlock(rendered);
    }
    wlr_output_state_finish(&state);
    wlr_scene_node_destroy(&scene->tree.node);
  }
  fx_effect_shader_unref(border);
  fx_effect_shader_unref(drag);
  return ok;
}

// A node's effect bounds are its enabled leaves' extents in node-local coordinates, and its animation expand is
// the largest expand among its own slots.
static bool test_effect_bounds(struct fixture* fixture) {
  struct fx_effect_shader* shader = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION, "vec4 animation(vec2 uv) { return umbriel_sample(uv); }", "effect-bounds"
  );
  bool ok = check(shader != NULL, "program compiles");
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_tree* tree = wlr_scene_tree_create(&scene->tree);
  wlr_scene_node_set_position(&tree->node, 7, 7);
  struct wlr_box box;
  ok &= check(!wlr_scene_node_effect_bounds(&tree->node, &box) && box.width == 0, "an empty tree has no bounds");
  const float white[4] = {1, 1, 1, 1};
  struct wlr_scene_rect* ring = wlr_scene_rect_create(tree, 10, 8, white);
  wlr_scene_node_set_position(&ring->node, -2, -1);
  struct wlr_scene_rect* hidden = wlr_scene_rect_create(tree, 4, 4, white);
  wlr_scene_node_set_position(&hidden->node, 9, 9);
  wlr_scene_node_set_enabled(&hidden->node, false);
  ok &= check(
      wlr_scene_node_effect_bounds(&tree->node, &box)
          && box.x == -2
          && box.y == -1
          && box.width == 10
          && box.height == 8,
      "bounds are node-local and skip disabled leaves"
  );
  ok &= check(wlr_scene_node_animation_expand(&tree->node) == 0, "no slots, no expand");
  struct fx_animation_parameters parameters = {
      .progress = 1, .linear_progress = 1, .direction = 1, .transition_id = 1, .expand = 5
  };
  wlr_scene_node_set_animation(&tree->node, FX_SLOT_DRAG, shader, &parameters);
  parameters.expand = 9;
  wlr_scene_node_set_animation(&tree->node, FX_SLOT_WINDOWS_IN, shader, &parameters);
  ok &= check(wlr_scene_node_animation_expand(&tree->node) == 5, "only expanding slots count");
  wlr_scene_node_destroy(&scene->tree.node);
  fx_effect_shader_unref(shader);
  return ok;
}

// At fractional scales a blur node's visible region grows by a physical
// pixel; the blur composite still paints only the node box.
static bool test_blur_bounds(struct fixture* fixture) {
  bool ok = true;
  const float scales[] = {1, 1.1f, 1.2f, 1.25f};
  for (size_t si = 0; si < sizeof(scales) / sizeof(scales[0]); ++si) {
    for (int radius = 0; radius <= 2; radius += 2) {
      for (int split = 0; split < 2; ++split) {
        fx_renderer_split_blur_composite_for_test(fixture->renderer, split);
        struct wlr_scene* scene = wlr_scene_create();
        struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
        scene->blur_data =
            (struct blur_data){.radius = 1, .num_passes = 1, .brightness = 0.25f, .contrast = 1, .saturation = 1};
        const float white[4] = {1, 1, 1, 1};
        wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, white);
        struct wlr_scene_blur* blur = wlr_scene_blur_create(&scene->tree, 5, 4);
        wlr_scene_node_set_position(&blur->node, 4, 4);
        if (radius > 0) {
          // Same content-wide inside clip used by a non-overlay SSD title fill.
          wlr_scene_blur_set_clipped_region(
              blur,
              (struct clipped_region){.area = {0, 0, 5, 9}, .corners = {radius, radius, radius, radius}, .inside = true}
          );
        }
        struct wlr_output_state state;
        wlr_output_state_init(&state);
        wlr_output_state_set_scale(&state, scales[si]);
        const struct wlr_drm_format* format = get_render_format(fixture, DRM_FORMAT_ARGB8888);
        struct wlr_swapchain* swapchain = wlr_swapchain_create(fixture->allocator, TEST_WIDTH, TEST_HEIGHT, format);
        struct wlr_scene_output_state_options options = {.swapchain = swapchain};
        ok &= check(wlr_scene_output_build_state(output, &state, &options), "blur renders");
        const int left = round(4 * scales[si]), top = left;
        const int right = round(9 * scales[si]), bottom = round(8 * scales[si]);
        const int cx = (left + right) / 2, cy = (top + bottom) / 2;
        uint8_t inside[4];
        ok &= fixture_read_pixel(fixture, state.buffer, cx, cy, inside);
        ok &= check(inside[0] < 128, "the blur darkens its own box");
        const int points[][2] = {{left - 1, cy}, {right, cy}, {cx, top - 1}, {cx, bottom}};
        for (size_t edge = 0; edge < 4; ++edge) {
          uint8_t outside[4];
          ok &= fixture_read_pixel(fixture, state.buffer, points[edge][0], points[edge][1], outside);
          if (outside[0] != 255) {
            fprintf(
                stderr, "blur fringe scale=%.2f radius=%d split=%d edge=%zu value=%u\n", scales[si], radius, split,
                edge, outside[0]
            );
            ok = false;
          }
        }
        wlr_output_state_finish(&state);
        wlr_swapchain_destroy(swapchain);
        wlr_scene_node_destroy(&scene->tree.node);
      }
    }
  }
  fx_renderer_split_blur_composite_for_test(fixture->renderer, false);
  return ok;
}

// Compare the incremental recolor with a full repaint, including every
// fractional edge. Probe the client interior, or the ring for an empty hole.
static bool test_border_color_damage(struct fixture* fixture) {
  const struct {
    float scale;
    enum wl_output_transform transform;
    double dx, dy, zoom;
    int height;
    struct fx_corner_radii corners;
    int cx, cy;
    bool expect_damage;
  } cases[] = {
      {1, WL_OUTPUT_TRANSFORM_NORMAL, 0, 0, 1, 10, {.top_right = 4}, 8, 9, false},
      {1, WL_OUTPUT_TRANSFORM_NORMAL, 0, 0, 1, 10, {.bottom_left = 4}, 8, 6, false},
      {1, WL_OUTPUT_TRANSFORM_NORMAL, 0.75, -0.75, 1, 10, {.top_left = 2, .bottom_right = 2}, 8, 7, false},
      {1, WL_OUTPUT_TRANSFORM_NORMAL, 0, 0, 1, 4, {2, 2, 2, 2}, 8, 5, false},
      {1, WL_OUTPUT_TRANSFORM_NORMAL, 0.25, 0.25, 1, 10, {6, 6, 6, 6}, 8, 8, true},
      {1, WL_OUTPUT_TRANSFORM_NORMAL, 0.25, 0.25, 1, 0, {0}, 8, 2, true},
      {1, WL_OUTPUT_TRANSFORM_NORMAL, 0, 0, 0.75, 10, {2, 2, 2, 2}, 6, 6, true},
      {1.25f, WL_OUTPUT_TRANSFORM_90, -0.25, 0.5, 1, 10, {.bottom_right = 2}, 10, 9, false},
      {1.25f, WL_OUTPUT_TRANSFORM_270, 0.5, -0.25, 1, 10, {.top_left = 2}, 10, 10, false},
  };
  const float red[4] = {1, 0, 0, 1}, blue[4] = {0, 0, 1, 1}, green[4] = {0, 1, 0, 1};
  bool ok = true;
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    wlr_output_state_set_scale(&state, cases[i].scale);
    wlr_output_state_set_transform(&state, cases[i].transform);
    ok &= check(wlr_output_commit_state(fixture->output, &state), "border output configuration commits");
    wlr_output_state_finish(&state);
    struct wlr_swapchain* swapchain = create_swapchain(fixture);
    if (!check(swapchain != NULL, "border swapchain")) {
      return false;
    }
    struct wlr_scene* scene = wlr_scene_create();
    struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
    wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, green);
    struct wlr_scene_border* border = wlr_scene_border_create(&scene->tree, red, red);
    wlr_scene_node_set_position(&border->node, 1, 1);
    const struct clipped_region hole = {.area = {2, 2, 10, cases[i].height}, .corners = cases[i].corners};
    wlr_scene_border_set_geometry(
        border, 14, cases[i].height + 4, 2, 0, hole, corner_radii_none(), corner_radii_none()
    );
    ok &=
        wlr_scene_node_set_fractional_transform(&border->node, cases[i].dx, cases[i].dy, cases[i].zoom, cases[i].zoom);
    ok &= warm_up(output, swapchain);
    wlr_scene_border_set_colors(border, blue, red);

    uint8_t pixels[TEST_HEIGHT][TEST_WIDTH][4], full[TEST_HEIGHT][TEST_WIDTH][4];
    struct wlr_buffer* buffer = render_frame(output, swapchain, &state);
    const bool read = buffer != NULL && read_buffer(fixture, buffer, DRM_FORMAT_ARGB8888, TEST_WIDTH * 4, pixels);
    ok &= check(read, "incremental border frame");
    if (read) {
      struct wlr_box probe = {cases[i].cx, cases[i].cy, 1, 1};
      wlr_box_transform(&probe, &probe, wlr_output_transform_invert(cases[i].transform), TEST_WIDTH, TEST_HEIGHT);
      const bool damaged = pixman_region32_contains_point(&state.damage, probe.x, probe.y, NULL);
      ok &= check(damaged == cases[i].expect_damage, "recolor skips only a safe interior strip");
      if (cases[i].height > 0) {
        ok &= check(pixels[probe.y][probe.x][1] > 250, "recolor preserves the green client");
      } else {
        ok &= check(pixels[probe.y][probe.x][0] > 250, "a border without a hole turns blue");
      }
      if (i < 2) {
        const int ring[][2] = {{2, 8}, {i == 0 ? 12 : 3, i == 0 ? 3 : 12}};
        for (size_t j = 0; j < sizeof(ring) / sizeof(ring[0]); ++j) {
          const int x = ring[j][0], y = ring[j][1];
          ok &= check(pixman_region32_contains_point(&state.damage, x, y, NULL), "edge and corner are damaged");
          ok &= check(pixels[y][x][0] > 250 && pixels[y][x][2] < 5, "edge and corner turn from red to blue");
        }
      }
    }
    wlr_buffer_unlock(buffer);
    wlr_output_state_finish(&state);

    scene_output_damage_whole(output);
    buffer = render_frame(output, swapchain, &state);
    ok &= check(
        read
            && buffer != NULL
            && read_buffer(fixture, buffer, DRM_FORMAT_ARGB8888, TEST_WIDTH * 4, full)
            && memcmp(pixels, full, sizeof(full)) == 0,
        "incremental border pixels match a full repaint"
    );
    wlr_buffer_unlock(buffer);
    wlr_output_state_finish(&state);
    wlr_scene_node_destroy(&scene->tree.node);
    wlr_swapchain_destroy(swapchain);
    if (!ok) {
      fprintf(stderr, "border recolor case %zu failed\n", i);
      return false;
    }
  }
  return true;
}

// A kept blur hides the layers below its marker, so they are not drawn under
// it. A node clip turns that off without changing the picture, which gives the
// reference. Rounded corners, partial pixels and live blurs above still need
// what lies below.
static bool test_blur_covered_bottom(struct fixture* fixture) {
  const struct {
    float scale;
    enum wl_output_transform transform;
    int radius;
    bool sdr, live, translucent, masked, clipped, effect;
  } cases[] = {
      {1, WL_OUTPUT_TRANSFORM_NORMAL, 0, false, false, false, false},
      {4.0f / 3.0f, WL_OUTPUT_TRANSFORM_90, 1, false, false, false, false},
      {1, WL_OUTPUT_TRANSFORM_NORMAL, 1, true, false, false, false},
      {1, WL_OUTPUT_TRANSFORM_NORMAL, 0, false, true, false, false},
      {1, WL_OUTPUT_TRANSFORM_NORMAL, 0, false, false, true, false},
      {1, WL_OUTPUT_TRANSFORM_NORMAL, 0, false, false, false, true},
      {4.0f / 3.0f, WL_OUTPUT_TRANSFORM_270, 1, false, false, false, true},
      {1, WL_OUTPUT_TRANSFORM_NORMAL, 0, false, false, false, false, true},
      {1, WL_OUTPUT_TRANSFORM_NORMAL, 0, .effect = true},
  };
  const float wallpaper[4] = {0.2f, 0.6f, 0.9f, 1}, mark[4] = {0.9f, 0.3f, 0.1f, 1}, stale[4] = {0.9f, 0.9f, 0, 0.9f};
  const struct wlr_output_image_description hdr = {
      .primaries = WLR_COLOR_NAMED_PRIMARIES_BT2020,
      .transfer_function = WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ,
  };
  bool ok = true;
  for (size_t i = 0; ok && i < sizeof(cases) / sizeof(cases[0]); ++i) {
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    wlr_output_state_set_scale(&state, cases[i].scale);
    wlr_output_state_set_transform(&state, cases[i].transform);
    ok &= check(wlr_output_commit_state(fixture->output, &state), "covered bottom output configuration commits");
    wlr_output_state_finish(&state);
    struct wlr_swapchain* swapchain = create_swapchain(fixture);
    struct wlr_scene* scene = wlr_scene_create();
    struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
    wlr_scene_set_blur_data(scene, 1, 1, 0, 1, 1, 1);
    wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, wallpaper);
    struct wlr_scene_rect* spot = wlr_scene_rect_create(&scene->tree, 3, 3, mark);
    wlr_scene_node_set_position(&spot->node, 4, 4);
    wlr_scene_optimized_blur_mark_dirty(wlr_scene_optimized_blur_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT));
    if (cases[i].effect) {
      // A window effect below the blur samples pixels that the blur hides later.
      struct wlr_scene_rect* below =
          wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, (const float[4]){0.1f, 0, 0, 0.2f});
      struct fx_effect_shader* mirror = fx_effect_shader_create(
          fixture->renderer, FX_EFFECT_WINDOW, "vec4 window(vec2 uv) { return umbriel_sample(1.0 - uv); }", "mirror"
      );
      ok &= check(mirror != NULL, "covered bottom window effect");
      wlr_scene_node_set_animation(&below->node, FX_SLOT_WINDOW, mirror, &(struct fx_animation_parameters){0});
      fx_effect_shader_unref(mirror);
    }
    struct wlr_scene_tree* window = wlr_scene_tree_create(&scene->tree);
    struct wlr_scene_blur* blur = wlr_scene_blur_create(window, 10, 10);
    wlr_scene_blur_set_should_only_blur_bottom_layer(blur, true);
    wlr_scene_blur_set_corner_radius(blur, cases[i].radius);
    wlr_scene_blur_set_alpha(blur, cases[i].translucent ? 0.5f : 1.0f);
    if (cases[i].clipped) {
      // The clip travels with the window, so its edges land between pixels too.
      wlr_scene_tree_set_clip(window, &(struct wlr_box){3, 0, 5, 10});
    }
    if (cases[i].masked) {
      // The window shows on its left half only, and says so. Stretched content fades out over several pixels.
      const int size = cases[i].radius > 0 ? 2 : 10;
      struct wlr_buffer* content = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, size, size);
      struct wlr_render_pass* pass =
          content != NULL ? wlr_renderer_begin_buffer_pass(fixture->renderer, content, NULL) : NULL;
      ok &= check(pass != NULL, "covered bottom window content");
      if (pass != NULL) {
        for (int half = 0; half < 2; ++half) {
          const struct wlr_render_rect_options fill = {
              .box = {half * size / 2, 0, size / 2, size},
              .color = half ? (struct wlr_render_color){0} : (struct wlr_render_color){0.3f, 0.3f, 0.3f, 1},
              .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
          };
          wlr_render_pass_add_rect(pass, &fill);
        }
        ok &= check(wlr_render_pass_submit(pass), "covered bottom window content submits");
      }
      struct wlr_scene_buffer* surface = wlr_scene_buffer_create(window, content);
      wlr_buffer_drop(content);
      pixman_region32_t opaque;
      pixman_region32_init_rect(&opaque, 0, 0, 5, 10);
      wlr_scene_buffer_set_opaque_region(surface, &opaque);
      pixman_region32_fini(&opaque);
      wlr_scene_buffer_set_dest_size(surface, 10, 10);
      wlr_scene_buffer_set_opacity(surface, 0.7f);
      wlr_scene_blur_set_transparency_mask_source(blur, surface);
      wlr_scene_blur_set_ignore_alpha(blur, 0.4f);
    }
    if (cases[i].live) {
      struct wlr_scene_blur* live = wlr_scene_blur_create(&scene->tree, 4, 4);
      wlr_scene_node_set_position(&live->node, 5, 5);
    }
    // Left behind in the target where a frame fails to paint. Translucent, so the kept blur stays in use.
    struct wlr_scene_rect* leftover = wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, stale);

    pixman_region32_t whole;
    pixman_region32_init_rect(&whole, 0, 0, 10, 10);
    for (int step = 0; ok && step < 6; ++step) {
      wlr_scene_node_set_position(&window->node, 1 + step / 3, 1);
      wlr_scene_node_set_fractional_transform(&window->node, (step % 3) * 0.3 - 0.3, 0.25, 1, 1);
      uint8_t pixels[2][TEST_HEIGHT][TEST_WIDTH][4];
      uint64_t filled[2];
      for (int reference = 0; ok && reference < 2; ++reference) {
        wlr_scene_node_set_clip_region(&blur->node, reference ? &whole : NULL);
        for (int frame = 0; ok && frame < 5; ++frame) {
          wlr_scene_node_set_enabled(&leftover->node, frame < 4);
          scene_output_damage_whole(output);
          fx_renderer_reset_stats_for_test(fixture->renderer);
          const struct wlr_scene_output_state_options options = {.swapchain = swapchain};
          wlr_output_state_init(&state);
          ok &= check(
              cases[i].sdr || wlr_output_state_set_image_description(&state, &hdr), "covered bottom image description"
          );
          ok &= check(
              wlr_scene_output_build_state(output, &state, &options)
                  && state.buffer != NULL
                  && read_buffer(fixture, state.buffer, DRM_FORMAT_ARGB8888, TEST_WIDTH * 4, pixels[reference]),
              "covered bottom frame"
          );
          scene_output_acknowledge_damage(output, &state);
          wlr_output_state_finish(&state);
        }
        filled[reference] = fx_renderer_get_stats_for_test(fixture->renderer).rect_pixels;
      }
      ok &= check(memcmp(pixels[0], pixels[1], sizeof(pixels[0])) == 0, "a covered bottom draws the same picture");
      // On this small output the live blur reaches every pixel the kept one covers.
      const bool stretched = cases[i].masked && cases[i].radius > 0;
      const bool covers = !cases[i].sdr && !cases[i].translucent && !cases[i].live && !cases[i].effect && !stretched;
      ok &= check(
          covers ? filled[0] < filled[1] : filled[0] == filled[1],
          "only an opaque kept blur on HDR output hides the bottom"
      );
    }
    pixman_region32_fini(&whole);
    wlr_scene_node_destroy(&scene->tree.node);
    wlr_swapchain_destroy(swapchain);
    if (!ok) {
      fprintf(stderr, "covered bottom case %zu failed\n", i);
    }
  }
  return ok;
}

// Smooth corners bend the hole's edge well past the radius. A recolor repaints
// that ink too, so the frame matches a full repaint.
static bool test_border_color_smooth_corner(struct fixture* fixture) {
  const float red[4] = {1, 0, 0, 1}, blue[4] = {0, 0, 1, 1}, green[4] = {0, 1, 0, 1};
  struct wlr_output_state config;
  wlr_output_state_init(&config);
  wlr_output_state_set_scale(&config, 1);
  wlr_output_state_set_transform(&config, WL_OUTPUT_TRANSFORM_NORMAL);
  const bool configured = wlr_output_commit_state(fixture->output, &config);
  wlr_output_state_finish(&config);
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  if (!check(configured && swapchain != NULL, "smooth corner output and swapchain")) {
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, green);
  struct wlr_scene_border* border = wlr_scene_border_create(&scene->tree, red, red);
  // The output shows the left edge from the end of the corner's radius down.
  wlr_scene_node_set_position(&border->node, 1, -23);
  const struct clipped_region hole = {.area = {1, 1, 198, 198}, .corners = {24, 24, 24, 24}};
  wlr_scene_border_set_geometry(border, 200, 200, 1, 0, hole, corner_radii_none(), corner_radii_none());
  bool ok = warm_up(output, swapchain);
  wlr_scene_border_set_colors(border, blue, blue);

  uint8_t pixels[2][TEST_HEIGHT][TEST_WIDTH][4];
  for (int full = 0; ok && full < 2; ++full) {
    if (full) {
      scene_output_damage_whole(output);
    }
    struct wlr_output_state state;
    struct wlr_buffer* buffer = render_frame(output, swapchain, &state);
    ok &= check(
        buffer != NULL && read_buffer(fixture, buffer, DRM_FORMAT_ARGB8888, TEST_WIDTH * 4, pixels[full]),
        "smooth corner frame"
    );
    wlr_buffer_unlock(buffer);
    wlr_output_state_finish(&state);
  }
  ok = ok && check(memcmp(pixels[0], pixels[1], sizeof(pixels[0])) == 0, "recolor repaints the smooth corners");
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

// Shader inputs cover their destination even when a capture draws only part of it.
static bool test_clipped_backdrop(struct fixture* fixture) {
  const float green[4] = {0, 1, 0, 1}, red[4] = {1, 0, 0, 1};
  struct wlr_scene* scene = wlr_scene_create();
  wlr_scene_set_blur_data(scene, 1, 0, 0, 1, 1, 1);
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, green);
  struct wlr_scene_tree* frame = wlr_scene_tree_create(&scene->tree);
  wlr_scene_node_set_position(&frame->node, 2, 2);
  struct wlr_scene_rect* sibling = wlr_scene_rect_create(frame, 1, 1, red);
  wlr_scene_node_set_position(&sibling->node, 10, 10);
  struct wlr_scene_blur* blur = wlr_scene_blur_create(frame, 12, 12);
  wlr_scene_blur_set_should_only_blur_bottom_layer(blur, false);
  pixman_region32_t clip;
  pixman_region32_init_rect(&clip, 0, 0, 4, 12);
  wlr_scene_node_set_clip_region(&blur->node, &clip);
  pixman_region32_fini(&clip);
  struct fx_effect_shader* material = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_BACKDROP,
      "vec4 backdrop(vec2 uv) { vec2 p = vec2(0.8, 0.5); return vec4(umbriel_sample_backdrop(p).g, "
      "umbriel_sample_blurred(p).g, umbriel_sample(p).g, 1); }",
      "clipped-material"
  );
  struct fx_effect_shader* identity = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION, "vec4 animation(vec2 uv) { return umbriel_sample(uv); }",
      "native-clipped-capture"
  );
  bool ok = check(material != NULL && identity != NULL, "clipped material compiles");
  wlr_scene_node_set_animation(&blur->node, FX_SLOT_WINDOW, material, NULL);
  wlr_scene_node_set_animation(&frame->node, FX_SLOT_WINDOWS_IN, identity, NULL);
  struct wlr_output_state state;
  struct wlr_buffer* rendered = fixture_render_scene(fixture, output, &state);
  ok &= check(rendered != NULL, "clipped material renders");
  if (rendered != NULL) {
    uint8_t pixel[4];
    ok &= fixture_read_pixel(fixture, rendered, 3, 8, pixel);
    ok &= check(
        pixel[1] > 250 && pixel[0] > 250 && pixel[2] > 250, "all material inputs are populated beyond the visible clip"
    );
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  wlr_scene_node_destroy(&scene->tree.node);
  fx_effect_shader_unref(identity);
  fx_effect_shader_unref(material);
  return ok;
}

// Raw and native preblurred inputs stay independent, including in captures.
static bool test_glass_inputs(struct fixture* fixture) {
  bool ok = true;
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1};
  for (int mode = 0; mode < 4; ++mode) {
    const bool blurred = mode & 1;
    struct wlr_scene* scene = wlr_scene_create();
    struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
    scene->blur_data.brightness = 0; // Native appearance controls must not darken this input.
    wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
    struct wlr_scene_rect* right = wlr_scene_rect_create(&scene->tree, 8, TEST_HEIGHT, white);
    wlr_scene_node_set_position(&right->node, 8, 0);
    struct wlr_scene_tree* frame = wlr_scene_tree_create(&scene->tree);
    struct wlr_scene_blur* blur = wlr_scene_blur_create(frame, 8, 8);
    wlr_scene_node_set_position(&blur->node, 4, 4);
    struct fx_effect_shader* shader = fx_effect_shader_create(
        fixture->renderer, FX_EFFECT_BACKDROP,
        "vec4 backdrop(vec2 uv) { vec2 p = vec2(0.3125, 0.5); "
        "return vec4(umbriel_sample_backdrop(p).r, umbriel_sample_blurred(p).r, 1, 1); }",
        "glass-inputs"
    );
    ok &= check(shader != NULL, "glass input shader compiles");
    fx_effect_shader_set_backdrop_input(shader, blurred ? 2 : 0, 2, 4);
    wlr_scene_node_set_animation(&blur->node, FX_SLOT_WINDOW, shader, NULL);
    for (int transform = 0; transform < 8; ++transform) {
      const struct render_data data = {
          .transform = transform,
          .scale = 1.25F,
          .logical = {0, 0, 16, 8},
          .trans_width = 20,
          .trans_height = 10,
      };
      const bool rotated = transform & WL_OUTPUT_TRANSFORM_90;
      const int width = rotated ? 10 : 20, height = rotated ? 20 : 10;
      pixman_region32_t damage;
      pixman_region32_init_rect(&damage, width / 2, height / 2, 1, 1);
      ok &= check(
          expand_damage_to_effects(output, scene_effects_get(scene, false), NULL, &data, &damage, false),
          "glass sampling support expands partial damage"
      );
      const pixman_box32_t* bounds = pixman_region32_extents(&damage);
      ok &= check(
          bounds->x1 >= 0 && bounds->y1 >= 0 && bounds->x2 <= width && bounds->y2 <= height,
          "glass sampling support stays within the transformed output"
      );
      pixman_region32_fini(&damage);
    }
    if (mode >= 2) {
      struct fx_effect_shader* identity = fx_effect_shader_create(
          fixture->renderer, FX_EFFECT_ANIMATION, "vec4 animation(vec2 uv) { return umbriel_sample(uv); }",
          "glass-input-capture"
      );
      wlr_scene_node_set_animation(&frame->node, FX_SLOT_WINDOWS_IN, identity, NULL);
      fx_effect_shader_unref(identity);
    }
    struct wlr_output_state state;
    struct wlr_buffer* rendered = fixture_render_scene(fixture, output, &state);
    ok &= check(rendered != NULL, "glass inputs render");
    if (rendered != NULL) {
      uint8_t pixel[4];
      ok &= fixture_read_pixel(fixture, rendered, 8, 8, pixel);
      ok &= check(pixel[2] < 5 && pixel[0] > 250, "raw input retains the black side of the edge");
      ok &= check(
          blurred ? pixel[1] > 10 && pixel[1] < 245 : pixel[1] < 5,
          "enabled blur crosses the edge; disabled blur returns raw input"
      );
      wlr_buffer_unlock(rendered);
    }
    wlr_output_state_finish(&state);
    wlr_scene_node_destroy(&scene->tree.node);
    fx_effect_shader_unref(shader);
  }
  return ok;
}

// A border program sees the client hole through umbriel_border_hole and
// umbriel_border_distance, and its result is cut out of the hole.
static bool test_border_geometry(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  // 12x12 ring at (2,2) with a 2px wall: the hole is 8x8 at (2,2) node-local.
  struct wlr_scene_border* border = wlr_scene_border_create(&scene->tree, white, white);
  wlr_scene_border_set_geometry(
      border, 12, 12, 2, 0, (struct clipped_region){.area = {2, 2, 8, 8}}, (struct fx_corner_radii){0},
      (struct fx_corner_radii){0}
  );
  wlr_scene_node_set_position(&border->node, 2, 2);
  struct fx_effect_shader* program = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_BORDER,
      "vec4 border(vec2 uv) { return vec4(0.0, 0.0, 1.0, 1.0) * step(0.0, umbriel_border_distance(uv)); }",
      "border-geometry"
  );
  bool ok = check(program != NULL, "border program compiles");
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  wlr_scene_node_set_animation(&border->node, FX_SLOT_BORDER_EFFECT, program, &parameters);
  struct wlr_output_state state;
  struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
  ok &= check(rendered != NULL, "renders");
  if (rendered != NULL) {
    uint8_t ring[4], hole[4], outside[4];
    const bool pixels_read = fixture_read_pixel(fixture, rendered, 3, 8, ring) // inside the 2px wall
        && fixture_read_pixel(fixture, rendered, 8, 8, hole)                   // hole centre
        && fixture_read_pixel(fixture, rendered, 0, 0, outside);               // past the node
    ok &= pixels_read;
    if (pixels_read) {
      ok &= check(ring[0] > 250 && ring[2] < 5, "the ring is blue where the distance is positive");
      ok &= check(hole[0] < 5 && hole[1] < 5 && hole[2] < 5, "the hole is cut out of the result");
      ok &= check(outside[0] < 5, "nothing draws past the border box");
    }
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  // Drawn again without geometry, the program sees no hole: the centre the
  // last composite cut is painted.
  uint8_t centre[4];
  ok &= render_animation(fixture, program, &parameters, 0, centre)
      && check(centre[0] > 250 && centre[3] > 250, "a draw without geometry does not reuse the previous hole");
  fx_effect_shader_unref(program);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// A view's border tree: the ring sits at a negative offset inside the tree, a
// sibling widens the tree's bounds past the ring, and the slot expands the
// drawn box. Absolute layout (16x16 output):
//   tree at (4,4); 1x1 rect child at (-3,-3) -> bounds start at (1,1)
//   12x13 border child at (-2,-2) -> (2,2); hole {2,3,8,8} -> x [4,12), y [5,13)
//   bottom-right hole radius 4, every other corner square; expand 2
static bool test_border_geometry_tree(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  struct wlr_scene_tree* tree = wlr_scene_tree_create(&scene->tree);
  wlr_scene_node_set_position(&tree->node, 4, 4);
  struct wlr_scene_rect* sibling = wlr_scene_rect_create(tree, 1, 1, white);
  wlr_scene_node_set_position(&sibling->node, -3, -3);
  struct wlr_scene_border* border = wlr_scene_border_create(tree, white, white);
  wlr_scene_border_set_geometry(
      border, 8, 8, 2, 0, (struct clipped_region){.area = {2, 2, 4, 4}}, corner_radii_none(), corner_radii_none()
  );
  pixman_region32_clear(&scene_output->pending_commit_damage);
  umbrielfx_scene_begin_update_batch(scene);
  wlr_scene_node_set_position(&border->node, -2, -2);
  wlr_scene_border_set_geometry(
      border, 12, 13, 2, 0, (struct clipped_region){.area = {2, 3, 8, 8}, .corners = {.bottom_right = 4}},
      (struct fx_corner_radii){0}, (struct fx_corner_radii){0}
  );
  wlr_scene_border_set_colors(border, black, white);
  bool ok = check(pixman_region32_empty(&scene_output->pending_commit_damage), "a batched recolor defers damage");
  umbrielfx_scene_end_update_batch(scene);
  ok &= check(
      pixman_region32_contains_point(&scene_output->pending_commit_damage, 2, 9, NULL),
      "the batch damages the border at its new position"
  );
  struct fx_effect_shader* program = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_BORDER,
      "vec4 border(vec2 uv) { return vec4(0.0, 0.0, 1.0, 1.0) * step(0.0, umbriel_border_distance(uv)); }",
      "border-geometry-tree"
  );
  ok &= check(program != NULL, "border program compiles");
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1, .expand = 2};
  wlr_scene_node_set_animation(&tree->node, FX_SLOT_BORDER_EFFECT, program, &parameters);
  pixman_region32_clear(&scene_output->pending_commit_damage);
  wlr_scene_border_set_colors(border, white, white);
  ok &= check(
      pixman_region32_contains_point(&scene_output->pending_commit_damage, 0, 9, NULL),
      "recolor damages the ancestor border effect's expanded margin"
  );
  struct wlr_output_state state;
  struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
  ok &= check(rendered != NULL, "renders");
  if (rendered != NULL) {
    uint8_t offset[4], shift[4], inside[4], rounded[4], square[4];
    const bool pixels_read = fixture_read_pixel(fixture, rendered, 3, 9, offset)
        && fixture_read_pixel(fixture, rendered, 2, 9, shift)
        && fixture_read_pixel(fixture, rendered, 11, 9, inside)
        && fixture_read_pixel(fixture, rendered, 11, 12, rounded)
        && fixture_read_pixel(fixture, rendered, 4, 5, square);
    ok &= pixels_read;
    if (pixels_read) {
      ok &= check(offset[0] > 250, "the hole starts at the ring's offset within the tree bounds");
      ok &= check(shift[0] > 250, "the hole moves with the expanded drawn box");
      ok &= check(inside[0] < 5, "the hole's right column is cut");
      ok &= check(rounded[0] > 250, "the bottom-right hole corner is rounded");
      ok &= check(square[0] < 5, "the top-left hole corner stays square");
    }
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  ok &= wlr_scene_node_set_fractional_transform(&tree->node, 0.2, 0.2, 0.5, 0.5);
  for (int transformed = 0; transformed < 8; ++transformed) {
    const enum wl_output_transform transform = transformed;
    wlr_output_state_init(&state);
    wlr_output_state_set_scale(&state, 1.5f);
    wlr_output_state_set_transform(&state, transform);
    ok &= check(wlr_output_commit_state(fixture->output, &state), "border output configuration commits");
    wlr_output_state_finish(&state);
    struct wlr_swapchain* swapchain = create_swapchain(fixture);
    if (!check(swapchain != NULL, "fractional border swapchain")) {
      ok = false;
      break;
    }
    rendered = render_frame(scene_output, swapchain, &state);
    ok &= check(rendered != NULL, "fractional border frame renders");
    if (rendered != NULL) {
      const int probes[][2] = {{5, 9}, {6, 7}, {7, 8}};
      for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); ++i) {
        struct wlr_box probe = {probes[i][0], probes[i][1], 1, 1};
        wlr_box_transform(&probe, &probe, wlr_output_transform_invert(transform), TEST_WIDTH, TEST_HEIGHT);
        uint8_t pixel[4];
        ok &= fixture_read_display_pixel(fixture, rendered, probe.x, probe.y, pixel)
            && check(i == 0 ? pixel[0] > 250 : pixel[0] < 5, "border effect hole matches its physical raster edges");
      }
      wlr_buffer_unlock(rendered);
    }
    wlr_output_state_finish(&state);
    wlr_swapchain_destroy(swapchain);
  }
  fx_effect_shader_unref(program);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// A ring whose border program emits only along its left `edge` logical px.
struct light_ring {
  struct wlr_box box; // logical
  int wall;           // logical
  float scale;
  enum wl_output_transform transform;
  float spread;
};

static const char kLeftEdgeSource[] =
    "uniform float edge;\n"
    "vec4 border(vec2 uv) { return uv.x * umbriel_size.x < edge ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(0.0); }";

// The buffer pixel under logical pixel (x, y) of a 16x16 output.
static void light_probe_at(const struct light_ring* ring, int x, int y, int* bx, int* by) {
  struct wlr_box box = {.x = x, .y = y, .width = 1, .height = 1};
  struct wlr_box scaled = {
      .x = (int)(box.x * ring->scale),
      .y = (int)(box.y * ring->scale),
      .width = (int)ring->scale,
      .height = (int)ring->scale
  };
  wlr_box_transform(&box, &scaled, wlr_output_transform_invert(ring->transform), TEST_WIDTH, TEST_HEIGHT);
  *bx = box.x;
  *by = box.y;
}

// Renders `ring` over black, with a light layer when `with_layer`, and reads
// the buffer pixels under the logical `probes`.
static bool render_light_ring(
    struct fixture* fixture, const struct light_ring* ring, bool with_layer, const int probes[][2], int probe_count,
    uint8_t out[][4]
) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  struct wlr_scene_border* border = wlr_scene_border_create(&scene->tree, white, white);
  wlr_scene_border_set_geometry(
      border, ring->box.width, ring->box.height, ring->wall, 0,
      (struct clipped_region){
          .area = {ring->wall, ring->wall, ring->box.width - 2 * ring->wall, ring->box.height - 2 * ring->wall}
      },
      (struct fx_corner_radii){0}, (struct fx_corner_radii){0}
  );
  wlr_scene_node_set_position(&border->node, ring->box.x, ring->box.y);
  if (with_layer) {
    wlr_scene_set_effect_light_layer(scene, wlr_scene_tree_create(&scene->tree));
  }
  struct fx_effect_shader* program =
      fx_effect_shader_create(fixture->renderer, FX_EFFECT_BORDER, kLeftEdgeSource, "border-light");
  bool ok = check(program != NULL, "border program compiles");
  struct fx_animation_parameters parameters = {
      .progress = 1,
      .linear_progress = 1,
      .direction = 1,
      .light = {.enabled = true, .spread = ring->spread, .intensity = 4, .threshold = 0.1f},
  };
  fx_parameters_add_uniform(&parameters, "edge", FX_UNIFORM_FLOAT, 1)->floats[0] = ring->wall;
  wlr_scene_node_set_animation(&border->node, FX_SLOT_BORDER_EFFECT, program, &parameters);

  struct wlr_output_state state;
  wlr_output_state_init(&state);
  wlr_output_state_set_scale(&state, ring->scale);
  wlr_output_state_set_transform(&state, ring->transform);
  const struct wlr_drm_format* format = get_render_format(fixture, DRM_FORMAT_ARGB8888);
  struct wlr_swapchain* swapchain =
      format != NULL ? wlr_swapchain_create(fixture->allocator, TEST_WIDTH, TEST_HEIGHT, format) : NULL;
  struct wlr_buffer* rendered = NULL;
  struct wlr_scene_output_state_options options = {.swapchain = swapchain};
  if (swapchain != NULL && wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL) {
    rendered = wlr_buffer_lock(state.buffer);
  }
  ok &= check(rendered != NULL, "renders");
  if (rendered != NULL) {
    for (int i = 0; i < probe_count; i++) {
      int x, y;
      light_probe_at(ring, probes[i][0], probes[i][1], &x, &y);
      ok &= fixture_read_pixel(fixture, rendered, x, y, out[i]);
    }
    wlr_buffer_unlock(rendered);
  }
  wlr_swapchain_destroy(swapchain);
  wlr_output_state_finish(&state);
  fx_effect_shader_unref(program);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// FP16 border captures retain very small alpha values around antialiased
// corners. Unpremultiplying them must not turn a below-threshold pixel into
// infinite emission which the blur spreads into a bright HDR patch.
static bool test_border_light_hdr_low_alpha(struct fixture* fixture) {
  struct wlr_output_state enable;
  wlr_output_state_init(&enable);
  wlr_output_state_set_enabled(&enable, true);
  wlr_output_state_set_custom_mode(&enable, TEST_WIDTH, TEST_HEIGHT, 0);
  bool ok = check(wlr_output_commit_state(fixture->output, &enable), "enable HDR light test output");
  wlr_output_state_finish(&enable);
  if (!ok) {
    return false;
  }

  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  struct wlr_scene_border* border = wlr_scene_border_create(&scene->tree, white, white);
  wlr_scene_border_set_geometry(
      border, 8, 8, 2, 0, (struct clipped_region){.area = {2, 2, 4, 4}}, (struct fx_corner_radii){0},
      (struct fx_corner_radii){0}
  );
  wlr_scene_node_set_position(&border->node, 4, 4);
  wlr_scene_set_effect_light_layer(scene, wlr_scene_tree_create(&scene->tree));
  wlr_scene_output_set_sdr_white_level(scene_output, 203.0f);
  struct fx_effect_shader* program = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_BORDER,
      "uniform float level; vec4 border(vec2 uv) { return vec4(level, 0.0, level, level); }",
      "border-light-hdr-low-alpha"
  );
  ok = check(program != NULL, "low-alpha border program compiles");
  if (ok) {
    struct fx_animation_parameters parameters = {
        .progress = 1,
        .linear_progress = 1,
        .direction = 1,
        .light = {.enabled = true, .spread = 3, .intensity = 0.1f, .threshold = 0.4f},
    };
    struct fx_uniform* level = fx_parameters_add_uniform(&parameters, "level", FX_UNIFORM_FLOAT, 1);
    const float levels[] = {0.0f, 1.0f / 16777216.0f, 1.0f / 1048576.0f, 1.0f / 65536.0f, 1.0f / 16384.0f, 1.0f};
    const enum wlr_color_transfer_function curves[] = {
        WLR_COLOR_TRANSFER_FUNCTION_GAMMA22,
        WLR_COLOR_TRANSFER_FUNCTION_SRGB,
    };
    for (size_t curve = 0; curve < sizeof(curves) / sizeof(curves[0]); curve++) {
      ok &= check(wlr_scene_output_set_sdr_transfer_function(scene_output, curves[curve]), "select HDR SDR curve");
      for (size_t sample = 0; sample < sizeof(levels) / sizeof(levels[0]); sample++) {
        level->floats[0] = levels[sample];
        wlr_scene_node_set_animation(&border->node, FX_SLOT_BORDER_EFFECT, program, &parameters);
        struct wlr_output_state state;
        wlr_output_state_init(&state);
        ok &= check(
            wlr_output_state_set_image_description(
                &state,
                &(struct wlr_output_image_description){
                    .primaries = WLR_COLOR_NAMED_PRIMARIES_BT2020,
                    .transfer_function = WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ,
                }
            ),
            "stage HDR output"
        );
        uint8_t pixel[4] = {0};
        const bool read = wlr_scene_output_build_state(scene_output, &state, NULL)
            && state.buffer != NULL
            && fixture_read_display_pixel(fixture, state.buffer, 2, 8, pixel);
        ok &= check(read, "read light outside the HDR border");
        if (read) {
          if (levels[sample] < 0.4f) {
            const bool dark = pixel[0] <= 1 && pixel[1] <= 1 && pixel[2] <= 1;
            if (!dark) {
              fprintf(
                  stderr, "curve %d alpha %a: outside pixel %u %u %u\n", curves[curve], (double)levels[sample],
                  pixel[0], pixel[1], pixel[2]
              );
            }
            ok &= check(dark, "below-threshold HDR border creates no light");
          } else {
            ok &= check(pixel[0] > 1 || pixel[2] > 1, "opaque control border emits visible light");
          }
        }
        wlr_output_state_finish(&state);
      }
    }
  }
  fx_effect_shader_unref(program);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// Light from a border slot spills past the border box on the emitting side
// only, into the light layer, only when the scene has one. The glow keeps its
// place on a scaled output and the same logical profile on a rotated one.
static bool test_border_light(struct fixture* fixture) {
  enum { SPILL, RING, FAR, ABOVE, CORNER, PROBES };
  uint8_t lit[PROBES][4], dark[PROBES][4];
  const struct light_ring square = {.box = {4, 4, 8, 8}, .wall = 2, .scale = 1, .spread = 3};
  // 2 px left of the ring, inside its left wall, 2 px right of the ring.
  const int square_probes[FAR + 1][2] = {{2, 8}, {5, 8}, {13, 8}};
  const bool square_read = render_light_ring(fixture, &square, true, square_probes, FAR + 1, lit)
      && render_light_ring(fixture, &square, false, square_probes, FAR + 1, dark);
  bool ok = square_read;
  if (square_read) {
    ok &= check(lit[RING][2] > 250 && dark[RING][2] > 250, "the emitting wall is red with and without light");
    ok &= check(lit[SPILL][2] > 20, "light spills red past the emitting side");
    ok &= check(lit[SPILL][2] < lit[RING][2], "the spill is dimmer than the ring");
    ok &= check(lit[FAR][2] < 8, "no light past the side that emits nothing");
    ok &= check(dark[SPILL][2] < 5 && dark[SPILL][1] < 5, "without a light layer nothing spills");
  }

  // The same buffer layout at scale 2: a 4x4 logical ring with 1 px walls.
  const struct light_ring scaled = {.box = {2, 2, 4, 4}, .wall = 1, .scale = 2, .spread = 3};
  const int scaled_probes[FAR + 1][2] = {{1, 4}, {2, 4}, {7, 4}};
  const bool scaled_read = render_light_ring(fixture, &scaled, true, scaled_probes, FAR + 1, lit);
  ok &= scaled_read;
  if (scaled_read) {
    ok &= check(lit[RING][2] > 250, "the scaled emitting wall is red");
    ok &=
        check(lit[SPILL][2] > 20 && lit[SPILL][2] < lit[RING][2], "light spills past the scaled ring's emitting side");
    ok &= check(lit[FAR][2] < 8, "no light past the scaled ring's dark side");
  }

  // A wide ring glows the same on a 90-degree output as on a normal one.
  const struct light_ring wide = {.box = {2, 6, 12, 4}, .wall = 1, .scale = 1, .spread = 4};
  struct light_ring rotated = wide;
  rotated.transform = WL_OUTPUT_TRANSFORM_90;
  const int wide_probes[PROBES][2] = {{1, 8}, {2, 8}, {15, 8}, {2, 3}, {0, 4}};
  const bool wide_read = render_light_ring(fixture, &wide, true, wide_probes, PROBES, lit)
      && render_light_ring(fixture, &rotated, true, wide_probes, PROBES, dark);
  ok &= wide_read;
  if (wide_read) {
    ok &= check(dark[RING][2] > 250, "the rotated emitting wall is red");
    ok &= check(lit[SPILL][2] > 12 && dark[SPILL][2] > 12, "light spills past the wide ring's emitting side");
    ok &= check(lit[FAR][2] < 8 && dark[FAR][2] < 8, "no light past the wide ring's dark side");
    bool same = true;
    for (int i = 0; i < PROBES; i++) {
      same &= abs(lit[i][2] - dark[i][2]) <= 4;
    }
    ok &= check(same, "the rotated glow matches the normal one");
  }
  return ok;
}

// Border light remains in ordinary effect captures and uses independent
// inputs when capture exclusion is active.
static bool test_border_light_capture(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  struct wlr_scene_border* border = wlr_scene_border_create(&scene->tree, white, white);
  wlr_scene_border_set_geometry(
      border, 8, 8, 2, 0, (struct clipped_region){.area = {2, 2, 4, 4}}, (struct fx_corner_radii){0},
      (struct fx_corner_radii){0}
  );
  wlr_scene_node_set_position(&border->node, 4, 4);
  wlr_scene_set_effect_light_layer(scene, wlr_scene_tree_create(&scene->tree));
  struct fx_effect_shader* program =
      fx_effect_shader_create(fixture->renderer, FX_EFFECT_BORDER, kLeftEdgeSource, "border-light-capture");
  struct fx_effect_shader* window = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, kSources[FX_EFFECT_WINDOW], "border-light-capture-window"
  );
  bool ok = check(swapchain != NULL && program != NULL && window != NULL, "capture swapchain and shaders");
  struct fx_animation_parameters parameters = {
      .progress = 1,
      .linear_progress = 1,
      .direction = 1,
      .light = {.enabled = true, .spread = 3, .intensity = 4, .threshold = 0.1f},
  };
  fx_parameters_add_uniform(&parameters, "edge", FX_UNIFORM_FLOAT, 1)->floats[0] = 2;
  wlr_scene_node_set_animation(&border->node, FX_SLOT_BORDER_EFFECT, program, &parameters);
  wlr_scene_node_set_animation(&border->node, FX_SLOT_WINDOW, window, &parameters);
  wlr_scene_output_set_effect_capture_policy(output, false);
  ok = ok && warm_up(output, swapchain);
  for (int frame = 0; ok && frame < 4; ++frame) {
    const bool excluded = frame == 3;
    ok &= check(umbrielfx_scene_node_set_capture_excluded(&border->node, excluded), "set border protection");
    const struct wlr_scene_output_state_options options = {
        .swapchain = swapchain,
        .effect_capture_pending = true,
        .capture_exclusion = frame == 1 || excluded,
    };
    scene_output_damage_whole(output);
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    const bool built = wlr_scene_output_build_state(output, &state, &options) && state.buffer != NULL;
    ok &= check(built, "build light capture");
    if (built) {
      uint8_t display[4], capture[4];
      const bool read = fixture_read_display_pixel(fixture, state.buffer, 2, 8, display)
          && fixture_read_pixel(fixture, state.buffer, 2, 8, capture);
      ok &= check(read, "read local and captured light spill");
      if (read) {
        ok &= check(display[2] > 20, "local border light remains visible");
        ok &= check(
            excluded ? capture[2] < 5 : capture[2] > 20,
            excluded ? "protected border light is absent from capture" : "eligible border light remains in capture"
        );
      }
    }
    wlr_output_state_finish(&state);
  }
  fx_effect_shader_unref(program);
  fx_effect_shader_unref(window);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

// The single light proxy in `layer`, or NULL when it holds none.
static struct wlr_scene_rect* light_proxy(struct wlr_scene_tree* layer) {
  if (wl_list_length(&layer->children) != 1) {
    return NULL;
  }
  struct wlr_scene_node* node = wl_container_of(layer->children.next, node, link);
  return node->type == WLR_SCENE_NODE_RECT ? wlr_scene_rect_from_node(node) : NULL;
}

static bool light_proxy_is(struct wlr_scene_tree* layer, int x, int y, int width, int height) {
  struct wlr_scene_rect* rect = light_proxy(layer);
  return rect != NULL && rect->node.x == x && rect->node.y == y && rect->width == width && rect->height == height;
}

// The red channel at (x, y) after a whole-damage frame, or -1 when the frame
// could not be rendered or read, so a "no light" check cannot pass on a failure.
static int light_spill_red(struct fixture* fixture, struct wlr_scene_output* scene_output, int x, int y) {
  uint8_t pixel[4];
  scene_output_damage_whole(scene_output);
  struct wlr_output_state state;
  struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
  int red = -1;
  if (rendered != NULL) {
    if (fixture_read_pixel(fixture, rendered, x, y, pixel)) {
      red = pixel[2];
    }
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  return red;
}

static bool light_spill_absent(struct fixture* fixture, struct wlr_scene_output* scene_output, int x, int y) {
  const int red = light_spill_red(fixture, scene_output, x, y);
  return red >= 0 && red < 5;
}

// A view-like border tree in a window tree below the light layer. The proxy
// covers the tree's bounds plus ceil(spread * 2 + 8) logical px, follows its
// placement, and exists only while the rules of the light layer allow it.
static bool test_border_light_lifecycle(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  struct wlr_scene_tree* window = wlr_scene_tree_create(&scene->tree);
  struct wlr_scene_tree* layer = wlr_scene_tree_create(&scene->tree);
  struct wlr_scene_tree* frame = wlr_scene_tree_create(window);
  wlr_scene_node_set_position(&frame->node, 4, 4);
  struct wlr_scene_border* border = wlr_scene_border_create(frame, white, white);
  const struct clipped_region hole = {.area = {2, 2, 4, 4}};
  wlr_scene_border_set_geometry(border, 8, 8, 2, 0, hole, (struct fx_corner_radii){0}, (struct fx_corner_radii){0});
  struct fx_effect_shader* program =
      fx_effect_shader_create(fixture->renderer, FX_EFFECT_BORDER, kLeftEdgeSource, "border-light-lifecycle");
  bool ok = check(program != NULL, "border program compiles");
  struct fx_animation_parameters parameters = {
      .progress = 1,
      .linear_progress = 1,
      .direction = 1,
      .light = {.enabled = true, .spread = 3, .intensity = 4, .threshold = 0.1f},
  };
  fx_parameters_add_uniform(&parameters, "edge", FX_UNIFORM_FLOAT, 1)->floats[0] = 2;
  wlr_scene_set_effect_light_layer(scene, layer);
  wlr_scene_node_set_animation(&frame->node, FX_SLOT_BORDER_EFFECT, program, &parameters);
  ok &= check(light_proxy_is(layer, -10, -10, 36, 36), "the proxy covers the bounds plus the margin");
  ok &= check(light_spill_red(fixture, scene_output, 2, 8) > 20, "the proxy draws the light");

  wlr_scene_border_set_geometry(border, 10, 8, 2, 0, hole, (struct fx_corner_radii){0}, (struct fx_corner_radii){0});
  ok &= check(light_proxy_is(layer, -10, -10, 38, 36), "the proxy follows a resized border child");
  wlr_scene_node_set_position(&window->node, 1, 0);
  ok &= check(light_proxy_is(layer, -9, -10, 38, 36), "the proxy follows a moved ancestor");

  struct wlr_scene_border* snapshot = wlr_scene_border_create(window, white, white);
  wlr_scene_border_set_geometry(snapshot, 8, 8, 2, 0, hole, (struct fx_corner_radii){0}, (struct fx_corner_radii){0});
  wlr_scene_node_copy_animations_for_snapshot(&snapshot->node, &frame->node);
  const struct fx_effect_requirements live_requirements = wlr_scene_node_effect_requirements(&frame->node);
  const struct fx_effect_requirements copied_requirements = wlr_scene_node_effect_requirements(&snapshot->node);
  ok &= check(
      live_requirements.persistent && live_requirements.light && !live_requirements.in_place,
      "live border requirements retain light"
  );
  ok &= check(
      copied_requirements.persistent && !copied_requirements.light && !copied_requirements.in_place,
      "snapshot requirements describe the frozen copy without adding light"
  );
  ok &= check(light_proxy(layer) != NULL, "a snapshot adds no light");
  wlr_scene_node_destroy(&snapshot->node);

  struct wlr_scene_rect* kept = light_proxy(layer);
  const struct fx_animation_parameters opening = {.transition_id = 1};
  wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOWS_IN, program, &opening);
  ok &= check(
      kept != NULL && light_proxy(layer) == kept && !kept->node.enabled,
      "a transient ancestor disables the proxy without destroying it"
  );
  ok &= check(light_spill_absent(fixture, scene_output, 3, 8), "nothing spills under a transient ancestor");
  wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOWS_IN, NULL, NULL);
  ok &= check(
      light_proxy_is(layer, -9, -10, 38, 36) && light_proxy(layer) == kept && kept->node.enabled,
      "the same proxy returns when the ancestor settles"
  );

  wlr_scene_node_raise_to_top(&window->node);
  ok &= check(wl_list_empty(&layer->children), "a border above the light layer emits nothing");
  ok &= check(light_spill_absent(fixture, scene_output, 3, 8), "nothing spills from above the layer");
  wlr_scene_node_raise_to_top(&layer->node);
  ok &= check(light_proxy(layer) != NULL, "raising the layer restores the light");

  struct wlr_scene_tree* other = wlr_scene_tree_create(&scene->tree);
  wlr_scene_set_effect_light_layer(scene, other);
  ok &= check(wl_list_empty(&layer->children), "switching layers empties the old one");
  ok &= check(light_proxy_is(other, -9, -10, 38, 36), "the new layer holds the proxy");
  wlr_scene_set_effect_light_layer(scene, NULL);
  ok &= check(wl_list_empty(&other->children), "unregistering the layer removes the proxy");
  ok &= check(light_spill_absent(fixture, scene_output, 3, 8), "no light without a layer");

  wlr_scene_set_effect_light_layer(scene, other);
  ok &= check(light_proxy(other) != NULL, "registering again restores the proxy");
  wlr_scene_node_destroy(&other->node);
  wlr_scene_node_set_position(&window->node, 2, 0);
  wlr_scene_node_set_animation(&frame->node, FX_SLOT_BORDER_EFFECT, NULL, NULL);
  wlr_scene_set_effect_light_layer(scene, layer);
  ok &= check(wl_list_empty(&layer->children), "no proxy without a border slot");
  wlr_scene_node_set_animation(&frame->node, FX_SLOT_BORDER_EFFECT, program, &parameters);
  ok &= check(light_proxy(layer) != NULL, "a new border slot gets a proxy");

  fx_effect_shader_unref(program);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// Moving a workspace must repaint unlit siblings outside the border light's damage.
static bool border_light_motion(struct fixture* fixture, bool horizontal, int direction) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct fx_effect_shader* program =
      fx_effect_shader_create(fixture->renderer, FX_EFFECT_BORDER, kLeftEdgeSource, "border-light-motion");
  if (!check(swapchain != NULL && program != NULL, "swapchain and border program")) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(program);
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, green[4] = {0, 1, 0, 1}, white[4] = {1, 1, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  struct wlr_scene_tree* workspace = wlr_scene_tree_create(&scene->tree);
  wlr_scene_rect_create(workspace, horizontal ? 12 : 16, horizontal ? 16 : 12, green);
  struct wlr_scene_tree* frame = wlr_scene_tree_create(workspace);
  wlr_scene_node_set_position(&frame->node, horizontal ? 0 : 20, horizontal ? 20 : 0);
  struct wlr_scene_border* border = wlr_scene_border_create(frame, white, white);
  const struct clipped_region hole = {.area = {2, 2, 4, 4}};
  wlr_scene_border_set_geometry(border, 8, 8, 2, 0, hole, (struct fx_corner_radii){0}, (struct fx_corner_radii){0});
  struct wlr_scene_tree* layer = wlr_scene_tree_create(&scene->tree);
  wlr_scene_set_effect_light_layer(scene, layer);
  struct fx_animation_parameters parameters = {
      .progress = 1,
      .linear_progress = 1,
      .direction = 1,
      .light = {.enabled = true, .spread = 3, .intensity = 4, .threshold = 0.1f},
  };
  wlr_scene_node_set_animation(&frame->node, FX_SLOT_BORDER_EFFECT, program, &parameters);
  bool ok = warm_up(output, swapchain);
  wlr_scene_node_set_position(&workspace->node, horizontal ? 2 * direction : 0, horizontal ? 0 : 2 * direction);
  const int vacated = direction < 0 ? 11 : 0;
  const int x = horizontal ? vacated : 2, y = horizontal ? 2 : vacated;
  ok &= check(
      pixman_region32_contains_point(&output->pending_commit_damage, x, y, NULL),
      "workspace motion damages the unfocused window's old pixels outside the light"
  );
  struct wlr_output_state state;
  struct wlr_buffer* buffer = render_frame(output, swapchain, &state);
  ok &= check(buffer != NULL, "workspace motion frame");
  if (buffer != NULL) {
    uint8_t pixel[4];
    ok &= fixture_read_pixel(fixture, buffer, x, y, pixel)
        && check(pixel[1] < 5, "workspace motion leaves no unfocused window trail");
    ok &=
        fixture_read_pixel(fixture, buffer, 5, 5, pixel) && check(pixel[1] > 250, "the moving window remains visible");
    wlr_buffer_unlock(buffer);
  }
  wlr_output_state_finish(&state);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  fx_effect_shader_unref(program);
  return ok;
}

static bool test_border_light_motion(struct fixture* fixture) {
  bool ok = true;
  for (int axis = 0; axis < 2; axis++) {
    for (int direction = -1; direction <= 1; direction += 2) {
      if (!border_light_motion(fixture, axis == 0, direction)) {
        fprintf(
            stderr, "FAIL: border light motion axis=%s direction=%d\n", axis == 0 ? "horizontal" : "vertical", direction
        );
        ok = false;
      }
    }
  }
  return ok;
}

// The visibility query tests a subtree's leaf visible regions against a layout box.
static bool test_visible_in_box(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  wlr_scene_output_create(scene, fixture->output);
  const float white[4] = {1, 1, 1, 1}, red[4] = {1, 0, 0, 1};
  struct wlr_scene_tree* frame = wlr_scene_tree_create(&scene->tree);
  wlr_scene_node_set_position(&frame->node, 4, 4);
  struct wlr_scene_rect* leaf = wlr_scene_rect_create(frame, 8, 8, white);
  const struct wlr_box output = {0, 0, TEST_WIDTH, TEST_HEIGHT};
  const struct wlr_box right = {10, 0, 6, TEST_HEIGHT};
  const struct wlr_box beyond = {TEST_WIDTH, 0, TEST_WIDTH, TEST_HEIGHT};
  bool ok = check(wlr_scene_node_visible_in_box(&frame->node, &output), "a tree with a visible leaf is visible");
  ok &= check(wlr_scene_node_visible_in_box(&leaf->node, &right), "a leaf partly inside the box is visible");
  ok &= check(!wlr_scene_node_visible_in_box(&frame->node, &beyond), "nothing is visible outside the box");
  struct wlr_scene_rect* cover = wlr_scene_rect_create(&scene->tree, 6, TEST_HEIGHT, red);
  wlr_scene_node_set_position(&cover->node, 10, 0);
  ok &= check(!wlr_scene_node_visible_in_box(&frame->node, &right), "an occluded part is not visible");
  ok &= check(wlr_scene_node_visible_in_box(&frame->node, &output), "the uncovered part still is");
  wlr_scene_node_set_enabled(&frame->node, false);
  ok &= check(!wlr_scene_node_visible_in_box(&leaf->node, &output), "a leaf under a disabled tree is not visible");
  ok &= check(!wlr_scene_node_visible_in_box(NULL, &output), "a null node is not visible");
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// An in-place window program reads what is already on the target (the blue
// background through a translucent client) and rewrites only its own
// rectangle, keeping the corner fringe.
static bool test_in_place(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float blue[4] = {0, 0, 1, 1}, quarter_red[4] = {0.25f, 0, 0, 0.25f};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
  struct wlr_scene_rect* window = wlr_scene_rect_create(&scene->tree, 8, 8, quarter_red);
  wlr_scene_node_set_position(&window->node, 4, 4);
  wlr_scene_rect_set_corner_radius(window, 3);
  // Swap red and blue of whatever is under the window: 0.25 red over blue becomes 0.75 red, 0.25 blue.
  struct fx_effect_shader* program = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, "vec4 window(vec2 uv) { return umbriel_sample(uv).bgra; }", "in-place"
  );
  bool ok = check(program != NULL, "window program compiles");
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOW, program, &parameters);
  struct wlr_output_state state;
  struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
  ok &= check(rendered != NULL, "renders");
  if (rendered != NULL) {
    uint8_t centre[4], corner[4], outside[4];
    const bool pixels_read = fixture_read_pixel(fixture, rendered, 8, 8, centre)
        && fixture_read_pixel(fixture, rendered, 4, 4, corner)
        && fixture_read_pixel(fixture, rendered, 2, 2, outside);
    ok &= pixels_read;
    if (pixels_read) {
      // Under the window: 0.25 red + 0.75 blue, swapped. Unswapped would be the reverse, a capture pure blue.
      ok &= check(
          centre[2] > 170 && centre[2] < 210 && centre[0] > 45 && centre[0] < 85,
          "the program read the backdrop through the translucent window"
      );
      ok &= check(corner[0] > 235 && corner[2] < 20, "the rounded corner keeps the untouched background");
      ok &= check(outside[0] > 250 && outside[2] < 5, "nothing outside the window changes");
    }
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  // When the target cannot be copied the window keeps its plain rendering, and the failure is logged once.
  fx_renderer_fail_target_copies_for_test(fixture->renderer, true);
  failure_logs = 0;
  failure_log_needle = "in-place effect";
  wlr_log_init(WLR_DEBUG, count_failure_logs);
  for (int frame = 0; frame < 2; frame++) {
    scene_output_damage_whole(scene_output);
    rendered = fixture_render_scene(fixture, scene_output, &state);
    ok &= check(rendered != NULL, "renders with a failed target copy");
    if (rendered != NULL) {
      uint8_t centre[4];
      ok &= fixture_read_pixel(fixture, rendered, 8, 8, centre)
          && check(
                centre[2] > 45 && centre[2] < 85 && centre[0] > 170 && centre[0] < 210,
                "a failed copy leaves the window as drawn"
          );
      wlr_buffer_unlock(rendered);
    }
    wlr_output_state_finish(&state);
  }
  wlr_log_init(WLR_ERROR, NULL);
  fx_renderer_fail_target_copies_for_test(fixture->renderer, false);
  ok &= check(failure_logs == 1, "a repeated copy failure is logged once");
  fx_effect_shader_unref(program);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

static bool test_window_order(struct fixture* fixture) {
  const float blue[4] = {0, 0, 1, 1}, quarter_red[4] = {0.25f, 0, 0, 0.25f}, white[4] = {1, 1, 1, 1};
  struct fx_effect_shader* glass = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_BACKDROP, "vec4 backdrop(vec2 uv) { return vec4(0, 1, 0, 1); }", "window-order-glass"
  );
  struct fx_effect_shader* window = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, "vec4 window(vec2 uv) { return vec4(0, 0, umbriel_sample(uv).g, 1); }",
      "window-order-window"
  );
  struct fx_effect_shader* overlay = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, "vec4 window(vec2 uv) { return vec4(0.25, 0, umbriel_sample(uv).b, 1); }",
      "window-order-overlay"
  );
  struct fx_effect_shader* identity = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION, "vec4 animation(vec2 uv) { return umbriel_sample(uv); }",
      "window-order-animation"
  );
  bool ok =
      check(glass != NULL && window != NULL && overlay != NULL && identity != NULL, "window-order programs compile");
  for (int captured = 0; ok && captured < 2; ++captured) {
    struct wlr_scene* scene = wlr_scene_create();
    struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
    wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
    struct wlr_scene_tree* frame = wlr_scene_tree_create(&scene->tree);
    wlr_scene_node_set_position(&frame->node, 2, 2);
    struct wlr_scene_blur* blur = wlr_scene_blur_create(frame, 12, 12);
    struct wlr_scene_tree* surface = wlr_scene_tree_create(frame);
    wlr_scene_rect_create(surface, 12, 12, quarter_red);
    struct wlr_scene_rect* text = wlr_scene_rect_create(surface, 2, 8, white);
    wlr_scene_node_set_position(&text->node, 3, 2);
    struct wlr_scene_tree* subsurface = wlr_scene_tree_create(surface);
    wlr_scene_node_set_position(&subsurface->node, 7, 3);
    wlr_scene_rect_create(subsurface, 3, 3, white);
    const struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
    wlr_scene_node_set_animation(&blur->node, FX_SLOT_WINDOW, glass, &parameters);
    wlr_scene_node_set_animation(&surface->node, FX_SLOT_WINDOW, window, &parameters);
    wlr_scene_node_set_animation(&surface->node, FX_SLOT_OVERLAY, overlay, &parameters);
    if (captured) {
      wlr_scene_node_set_animation(&frame->node, FX_SLOT_WINDOWS_IN, identity, &parameters);
    }
    struct wlr_output_state state;
    struct wlr_buffer* rendered = fixture_render_scene(fixture, output, &state);
    ok &= check(rendered != NULL, "window-order scene renders");
    if (rendered != NULL) {
      uint8_t material[4], glyph[4], child[4], outside[4];
      ok &= fixture_read_pixel(fixture, rendered, 3, 8, material)
          && check(
                abs(material[2] - 64) < 4 && material[1] < 5 && abs(material[0] - 191) < 4,
                "glass, translucent client, window shader and overlay compose in order"
          );
      ok &= fixture_read_pixel(fixture, rendered, 5, 6, glyph)
          && check(abs(glyph[2] - 64) < 4 && glyph[1] < 5 && glyph[0] > 250, "window and overlay shade opaque text");
      ok &= fixture_read_pixel(fixture, rendered, 10, 6, child)
          && check(
                abs(child[2] - 64) < 4 && child[1] < 5 && child[0] > 250, "window and overlay shade opaque subsurface"
          );
      ok &= fixture_read_pixel(fixture, rendered, 0, 0, outside)
          && check(outside[0] > 250 && outside[1] < 5 && outside[2] < 5, "outside the window remains untouched");
      wlr_buffer_unlock(rendered);
    }
    wlr_output_state_finish(&state);
    wlr_scene_node_destroy(&scene->tree.node);
  }
  fx_effect_shader_unref(identity);
  fx_effect_shader_unref(overlay);
  fx_effect_shader_unref(window);
  fx_effect_shader_unref(glass);
  return ok;
}

// Passes sample the previous result while raw input and histories stay independent.
static bool test_material_passes(struct fixture* fixture) {
  bool ok = true;
  const float black[4] = {0, 0, 0, 1}, blue[4] = {0, 0, 1, 1};
  for (int mode = 0; mode < 4; ++mode) {
    const bool backdrop = mode % 2;
    const enum fx_effect_kind kind = backdrop ? FX_EFFECT_BACKDROP : FX_EFFECT_WINDOW;
    struct fx_effect_shader* head = fx_effect_shader_create(
        fixture->renderer, kind,
        backdrop ? "vec4 backdrop(vec2 uv) { return vec4(0.25,0,0,1); }"
                 : "vec4 window(vec2 uv) { return vec4(0.25,0,0,1); }",
        "material-head"
    );
    struct fx_effect_shader* tail = fx_effect_shader_create(
        fixture->renderer, kind,
        backdrop
            ? "vec4 backdrop(vec2 uv) { return vec4(umbriel_sample(uv).r, 0.5, umbriel_sample_backdrop(uv).b, 1); }"
            : "vec4 window(vec2 uv) { return vec4(umbriel_sample(uv).r, 0.5, umbriel_sample_backdrop(uv).b, 1); }",
        "material-tail"
    );
    ok &= check(head != NULL && tail != NULL && fx_effect_shader_append_pass(head, tail), "material chain compiles");
    ok &= check(!fx_effect_shader_append_pass(tail, head), "nested/cyclic material chains rejected");
    if (mode >= 2) {
      for (unsigned i = 2; i < FX_MATERIAL_MAX_PASSES; ++i) {
        ok &= check(fx_effect_shader_append_pass(head, tail), "material accepts another pass up to the limit");
      }
      ok &= check(!fx_effect_shader_append_pass(head, tail), "material rejects a pass beyond the limit");
    }
    struct wlr_scene* scene = wlr_scene_create();
    struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
    wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, backdrop ? blue : black);
    struct wlr_scene_tree* frame = wlr_scene_tree_create(&scene->tree);
    struct wlr_scene_node* node =
        backdrop ? &wlr_scene_blur_create(frame, 8, 8)->node : &wlr_scene_rect_create(frame, 8, 8, blue)->node;
    if (mode >= 2) {
      struct fx_effect_shader* identity = fx_effect_shader_create(
          fixture->renderer, FX_EFFECT_ANIMATION, "vec4 animation(vec2 uv) { return umbriel_sample(uv); }",
          "material-capture"
      );
      wlr_scene_node_set_animation(&frame->node, FX_SLOT_WINDOWS_IN, identity, NULL);
      fx_effect_shader_unref(identity);
    }
    wlr_scene_node_set_position(node, 4, 4);
    wlr_scene_node_set_animation(node, FX_SLOT_WINDOW, head, NULL);
    struct wlr_output_state state;
    struct wlr_buffer* rendered = fixture_render_scene(fixture, output, &state);
    ok &= check(rendered != NULL, "multipass material renders");
    if (rendered != NULL) {
      uint8_t pixel[4];
      ok &= fixture_read_pixel(fixture, rendered, 8, 8, pixel)
          && check(
                abs(pixel[2] - 64) < 4 && abs(pixel[1] - 128) < 4 && pixel[0] > 250,
                "tail reads head red and original input blue"
          );
      wlr_buffer_unlock(rendered);
    }
    wlr_output_state_finish(&state);
    wlr_scene_node_destroy(&scene->tree.node);
    fx_effect_shader_unref(head);
    fx_effect_shader_unref(tail);
  }
  // Both passes need separate previous-frame histories and second-pass-only
  // uniforms must participate in frame scheduling.
  struct fx_effect_shader* head = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW,
      "vec4 window(vec2 uv) { return vec4(umbriel_sample_previous(uv).r + 0.0625, 0, 0, 1); }", "material-history-head"
  );
  struct fx_effect_shader* tail = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW,
      "vec4 window(vec2 uv) { return vec4(umbriel_sample(uv).r, umbriel_sample_previous(uv).g + 0.125, "
      "0.0001*sin(umbriel_time), 1); }",
      "material-history-tail"
  );
  ok &= check(head != NULL && tail != NULL && fx_effect_shader_append_pass(head, tail), "feedback chain compiles");
  ok &= check(fx_effect_shader_reads(head, "umbriel_time"), "tail-only time is visible to scheduling");
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  struct wlr_scene_rect* client = wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  wlr_scene_node_set_animation(&client->node, FX_SLOT_WINDOW, head, NULL);
  for (int frame = 1; frame <= 3; ++frame) {
    scene_output_damage_whole(output);
    struct wlr_output_state state;
    struct wlr_buffer* rendered = fixture_render_scene(fixture, output, &state);
    ok &= check(rendered != NULL, "multipass feedback frame");
    if (rendered != NULL) {
      uint8_t pixel[4];
      ok &= fixture_read_pixel(fixture, rendered, 8, 8, pixel)
          && check(
                abs(pixel[2] - 16 * frame) < 4 && abs(pixel[1] - 32 * frame) < 4,
                "each pass advances only its own history"
          );
      wlr_buffer_unlock(rendered);
    }
    wlr_output_state_finish(&state);
  }
  wlr_scene_node_destroy(&scene->tree.node);
  fx_effect_shader_unref(head);
  fx_effect_shader_unref(tail);
  return ok;
}

// A mirror program reads the far side of its rectangle. After a small change
// on one side, the mirrored pixels on the other side must update too, even
// though only the small area was damaged.
static bool test_damage_expansion(struct fixture* fixture) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct fx_effect_shader* mirror = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, "vec4 window(vec2 uv) { return umbriel_sample(vec2(1.0 - uv.x, uv.y)); }",
      "mirror"
  );
  if (!check(swapchain != NULL && mirror != NULL, "swapchain and mirror program")) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(mirror);
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1}, red[4] = {1, 0, 0, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  // The effect node: a 12x12 tree at (2,2) holding a white background and a 2x2 marker that moves.
  struct wlr_scene_tree* window = wlr_scene_tree_create(&scene->tree);
  wlr_scene_node_set_position(&window->node, 2, 2);
  wlr_scene_rect_create(window, 12, 12, white);
  struct wlr_scene_rect* marker = wlr_scene_rect_create(window, 2, 2, red);
  wlr_scene_node_set_position(&marker->node, 0, 5); // left edge, middle rows
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOW, mirror, &parameters);
  bool ok = warm_up(scene_output, swapchain);
  scene_output_damage_whole(scene_output);
  struct wlr_output_state state;
  struct wlr_buffer* buffer = render_frame(scene_output, swapchain, &state);
  ok &= check(buffer != NULL, "whole-damage frame");
  if (buffer != NULL) {
    uint8_t pixel[4];
    ok &= fixture_read_pixel(fixture, buffer, 12, 8, pixel)
        && check(pixel[2] > 250 && pixel[1] < 5, "a whole-damage frame mirrors the marker to the right edge");
    wlr_buffer_unlock(buffer);
  }
  wlr_output_state_finish(&state);
  pixman_region32_t* pending = &scene_output->pending_commit_damage;
  ok &= check(pixman_region32_empty(pending), "acknowledged frames leave no pending damage");
  // Move the marker down by 4 rows. Only the two small rects are damaged by the scene; the mirrored copy at
  // the right edge lies outside that damage and must still update.
  wlr_scene_node_set_position(&marker->node, 0, 9);
  ok &= check(
      pixman_region32_not_empty(pending) && !pixman_region32_contains_point(pending, 12, 8, NULL),
      "the move damages only the marker's rows on the left"
  );
  buffer = render_frame(scene_output, swapchain, &state);
  ok &= check(buffer != NULL, "partial-damage frame");
  if (buffer != NULL) {
    uint8_t old_spot[4], new_spot[4];
    ok &= fixture_read_pixel(fixture, buffer, 12, 8, old_spot)
        && check(old_spot[2] > 250 && old_spot[1] > 250, "the stale mirrored marker was repainted white");
    ok &= fixture_read_pixel(fixture, buffer, 12, 12, new_spot)
        && check(new_spot[2] > 250 && new_spot[1] < 5, "the moved marker is mirrored at its new rows");
    wlr_buffer_unlock(buffer);
  }
  wlr_output_state_finish(&state);
  fx_effect_shader_unref(mirror);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

// Renders the pending damage, then everything, and compares the two frames. `changed` reports whether the frame
// differs from `last`, which takes the full one.
static bool partial_matches_full(
    struct fixture* fixture, struct wlr_scene_output* scene_output, struct wlr_swapchain* swapchain,
    uint8_t last[TEST_WIDTH * TEST_HEIGHT * 4], bool* changed
) {
  uint8_t frames[2][TEST_WIDTH * TEST_HEIGHT * 4];
  bool ok = true;
  for (int i = 0; i < 2; i++) {
    if (i == 1) {
      scene_output_damage_whole(scene_output);
    }
    struct wlr_output_state state;
    struct wlr_buffer* buffer = render_frame(scene_output, swapchain, &state);
    ok &= buffer != NULL;
    for (int p = 0; ok && p < TEST_WIDTH * TEST_HEIGHT; p++) {
      ok &= fixture_read_pixel(fixture, buffer, p % TEST_WIDTH, p / TEST_WIDTH, frames[i] + p * 4);
    }
    if (buffer != NULL) {
      wlr_buffer_unlock(buffer);
    }
    wlr_output_state_finish(&state);
  }
  *changed = false;
  for (int c = 0; ok && c < TEST_WIDTH * TEST_HEIGHT * 4; c++) {
    *changed |= abs(frames[1][c] - last[c]) > 8;
    if (abs(frames[0][c] - frames[1][c]) > 2) {
      fprintf(
          stderr, "  (%d,%d) is %u, %u in a full repaint\n", c / 4 % TEST_WIDTH, c / 4 / TEST_WIDTH, frames[0][c],
          frames[1][c]
      );
      ok = false;
    }
  }
  memcpy(last, frames[1], sizeof(frames[1]));
  return ok;
}

// A cast shadow follows its source: a change inside the source repaints the shadow it casts, also where the shadow
// lies outside the change. A change out of the shadow's reach, or under a regular shadow, repaints only itself.
static bool test_cast_shadow_damage(struct fixture* fixture) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct fx_effect_shader* program = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_BORDER, "vec4 border(vec2 uv) { return umbriel_sample(uv); }", "copy"
  );
  if (!check(swapchain != NULL && program != NULL, "swapchain and program")) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(program);
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1}, blue[4] = {0, 0, 1, 1}, clear[4] = {0, 0, 0, 0};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  // A 6x6 window at (1,1) whose shadow, 1 px soft, falls 7 px right of it.
  struct wlr_scene_tree* window = wlr_scene_tree_create(&scene->tree);
  wlr_scene_node_set_position(&window->node, 1, 1);
  struct wlr_scene_rect* content = wlr_scene_rect_create(window, 6, 6, white);
  struct wlr_scene_rect* corner = wlr_scene_rect_create(window, 1, 1, white);
  wlr_scene_node_set_position(&corner->node, 1, 1);
  struct wlr_scene_tree* tree = wlr_scene_tree_create(window);
  struct wlr_scene_border* border = wlr_scene_border_create(tree, white, white);
  wlr_scene_border_set_geometry(
      border, 6, 6, 1, 0, (struct clipped_region){.area = {1, 1, 4, 4}}, (struct fx_corner_radii){0},
      (struct fx_corner_radii){0}
  );
  struct wlr_scene_shadow* shadow = wlr_scene_shadow_create(&scene->tree, 8, 8, 0, 1, blue);
  wlr_scene_node_set_position(&shadow->node, 7, 0);
  wlr_scene_shadow_set_clipped_region(shadow, (struct clipped_region){.area = {-6, 1, 6, 6}});
  wlr_scene_node_place_below(&shadow->node, &window->node);
  wlr_scene_shadow_set_animation_source(shadow, &window->node, blue);
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  wlr_scene_node_set_animation(&tree->node, FX_SLOT_BORDER_EFFECT, program, &parameters);

  bool ok = warm_up(scene_output, swapchain);
  uint8_t last[TEST_WIDTH * TEST_HEIGHT * 4] = {0};
  bool changed;
  ok &= check(partial_matches_full(fixture, scene_output, swapchain, last, &changed), "the first frame renders");
  const int cast_blue = last[(4 * TEST_WIDTH + 11) * 4];
  ok &= check(cast_blue > 100, "the shadow falls beside the window");

  wlr_scene_rect_set_color(content, clear);
  ok &= check(
      partial_matches_full(fixture, scene_output, swapchain, last, &changed) && changed,
      "content turning transparent repaints its shadow"
  );
  ok &= check(last[(4 * TEST_WIDTH + 11) * 4] < cast_blue - 50, "transparent content casts less shadow");
  wlr_scene_rect_set_color(content, white);
  ok &= check(
      partial_matches_full(fixture, scene_output, swapchain, last, &changed) && changed,
      "content turning opaque repaints its shadow"
  );
  wlr_scene_node_set_enabled(&content->node, false);
  ok &= check(
      partial_matches_full(fixture, scene_output, swapchain, last, &changed) && changed,
      "hidden content repaints its shadow"
  );
  wlr_scene_node_set_enabled(&content->node, true);
  ok &= check(
      partial_matches_full(fixture, scene_output, swapchain, last, &changed) && changed,
      "shown content repaints its shadow"
  );
  // Losing the effect turns the cast shadow into a regular one, and gaining it turns it back.
  for (int clear = 0; clear < 2; clear++) {
    if (clear) {
      wlr_scene_node_clear_animations(&tree->node);
    } else {
      wlr_scene_node_set_animation(&tree->node, FX_SLOT_BORDER_EFFECT, NULL, NULL);
    }
    ok &= check(
        partial_matches_full(fixture, scene_output, swapchain, last, &changed) && changed,
        "losing the effect repaints the shadow"
    );
    wlr_scene_node_set_animation(&tree->node, FX_SLOT_BORDER_EFFECT, program, &parameters);
    ok &= check(
        partial_matches_full(fixture, scene_output, swapchain, last, &changed) && changed,
        "gaining the effect repaints the shadow"
    );
  }

  struct wlr_scene_rect* above = wlr_scene_rect_create(&scene->tree, 1, 1, white);
  wlr_scene_node_set_position(&above->node, 2, 5);
  // The shadow of the window's corner falls around (9,2), far from the shadow's other end.
  const struct damage_case {
    bool cast;
    struct wlr_scene_rect* changed;
    int x, y;
    bool damaged;
    const char* what;
  } cases[] = {
      {true, corner, 9, 2, true, "a small change damages its own shadow"},
      {true, corner, 13, 6, false, "a small change leaves the rest of the shadow alone"},
      {true, above, 9, 5, false, "a change above the window leaves its shadow alone"},
      {false, corner, 9, 2, false, "a change leaves a regular shadow alone"},
  };
  for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    wlr_scene_node_set_animation(&tree->node, FX_SLOT_BORDER_EFFECT, cases[i].cast ? program : NULL, &parameters);
    ok &= warm_up(scene_output, swapchain);
    const float half[4] = {0, 0, 0, 0.5f};
    wlr_scene_rect_set_color(cases[i].changed, cases[i].changed->color[3] > 0.7f ? half : white);
    struct wlr_output_state state;
    struct wlr_buffer* buffer = render_frame(scene_output, swapchain, &state);
    ok &= check(
        buffer != NULL
            && pixman_region32_contains_point(&state.damage, cases[i].x, cases[i].y, NULL) == cases[i].damaged,
        cases[i].what
    );
    if (buffer != NULL) {
      wlr_buffer_unlock(buffer);
    }
    wlr_output_state_finish(&state);
  }

  // A shadow reaching past the output's edge damages only the output.
  wlr_scene_node_set_animation(&tree->node, FX_SLOT_BORDER_EFFECT, program, &parameters);
  wlr_scene_node_set_position(&shadow->node, 11, 0);
  wlr_scene_shadow_set_clipped_region(shadow, (struct clipped_region){.area = {-10, 1, 6, 6}});
  ok &= warm_up(scene_output, swapchain);
  wlr_scene_rect_set_color(content, clear);
  struct wlr_output_state state;
  struct wlr_buffer* buffer = render_frame(scene_output, swapchain, &state);
  const pixman_box32_t* extents = pixman_region32_extents(&state.damage);
  ok &= check(
      buffer != NULL && pixman_region32_contains_point(&state.damage, TEST_WIDTH - 1, 4, NULL),
      "the shadow at the output's edge is damaged"
  );
  ok &= check(
      extents->x1 >= 0 && extents->y1 >= 0 && extents->x2 <= TEST_WIDTH && extents->y2 <= TEST_HEIGHT,
      "commit damage stays inside the output"
  );
  if (buffer != NULL) {
    wlr_buffer_unlock(buffer);
  }
  wlr_output_state_finish(&state);
  fx_effect_shader_unref(program);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

static struct wlr_buffer* capture_test_buffer(struct fixture* fixture, const float color[4]) {
  struct wlr_buffer* buffer = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, TEST_WIDTH, TEST_HEIGHT);
  if (buffer == NULL) {
    return NULL;
  }
  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(fixture->renderer, buffer, NULL);
  if (pass == NULL) {
    wlr_buffer_drop(buffer);
    return NULL;
  }
  wlr_render_pass_add_rect(
      pass,
      &(struct wlr_render_rect_options){
          .box = {0, 0, TEST_WIDTH, TEST_HEIGHT},
          .color = {color[0], color[1], color[2], color[3]},
          .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      }
  );
  if (!wlr_render_pass_submit(pass)) {
    wlr_buffer_drop(buffer);
    return NULL;
  }
  return buffer;
}

struct capture_test_samples {
  struct wl_listener listener;
  unsigned count;
};

static void capture_test_sample(struct wl_listener* listener, void* data) {
  (void)data;
  struct capture_test_samples* samples = wl_container_of(listener, samples, listener);
  samples->count++;
}

// Independently observe local/captured pixels and sampling of buffers used only
// by one composition. A fully covered buffer must retain its display visibility.
static bool test_capture_exclusion(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  wlr_scene_set_blur_data(scene, 0, 0, 0, 1, 1, 1);
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  const float blue[4] = {0, 0, 1, 1}, green[4] = {0, 1, 0, 1}, red[4] = {1, 0, 0, 1};
  struct wlr_scene_tree* desktop = wlr_scene_tree_create(&scene->tree);
  struct wlr_scene_tree* content = wlr_scene_tree_create(desktop);
  struct wlr_buffer* underneath_buffer = capture_test_buffer(fixture, blue);
  struct wlr_scene_buffer* underneath = wlr_scene_buffer_create(content, underneath_buffer);
  wlr_buffer_drop(underneath_buffer);
  struct wlr_scene_tree* protected = wlr_scene_tree_create(desktop);
  struct wlr_buffer* top_buffer = capture_test_buffer(fixture, red);
  struct wlr_scene_buffer* top = wlr_scene_buffer_create(protected, top_buffer);
  wlr_buffer_drop(top_buffer);
  pixman_region32_t opaque;
  pixman_region32_init_rect(&opaque, 0, 0, TEST_WIDTH, TEST_HEIGHT);
  wlr_scene_buffer_set_opaque_region(top, &opaque);
  pixman_region32_fini(&opaque);
  struct capture_test_samples lower_samples = {.listener.notify = capture_test_sample};
  struct capture_test_samples top_samples = {.listener.notify = capture_test_sample};
  wl_signal_add(&underneath->events.output_sample, &lower_samples.listener);
  wl_signal_add(&top->events.output_sample, &top_samples.listener);
  bool ok = check(umbrielfx_scene_node_set_capture_excluded(&protected->node, true), "tag subtree");
  struct wlr_scene_output_state_options options = {.swapchain = swapchain, .capture_exclusion = true};
  for (int frame = 0; frame < 3; ++frame) {
    if (frame == 1) {
      // This node is completely occluded on the display, but must still damage capture.
      struct wlr_buffer* updated = capture_test_buffer(fixture, green);
      wlr_scene_buffer_set_buffer(underneath, updated);
      wlr_buffer_drop(updated);
    } else if (frame == 2) {
      // Exclusion must not bypass a disabled desktop ancestor (e.g. the lock scene).
      wlr_scene_node_set_enabled(&desktop->node, false);
    }
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    bool built = wlr_scene_output_build_state(output, &state, &options) && state.buffer != NULL;
    ok &= check(built, "build excluded frame");
    if (built) {
      uint8_t display[4] = {0}, capture[4] = {0};
      ok &= fixture_read_display_pixel(fixture, state.buffer, 8, 8, display);
      ok &= fixture_read_pixel(fixture, state.buffer, 8, 8, capture);
      if (frame < 2) {
        ok &= check(display[2] > 250 && display[1] < 5 && display[0] < 5, "local display retains protected red");
        ok &= check(capture[2] < 5 && capture[frame == 0 ? 0 : 1] > 250, "capture reveals updating covered content");
        ok &= check(pixman_region32_empty(&underneath->node.visible), "display visibility stays occluded");
        ok &= check(lower_samples.count == (unsigned)frame + 1, "capture-only buffer sampled once per frame");
        ok &= check(top_samples.count == (unsigned)frame + 1, "display-only protected buffer sampled once per frame");
      } else {
        ok &= check(capture[0] < 5 && capture[1] < 5 && capture[2] < 5, "disabled desktop stays hidden in capture");
      }
    }
    wlr_output_state_finish(&state);
  }
  wlr_scene_node_set_enabled(&desktop->node, true);
  wlr_scene_tree_set_clip(content, &(struct wlr_box){0, 0, 8, TEST_HEIGHT});
  struct wlr_output_state clipped;
  wlr_output_state_init(&clipped);
  bool clipped_built = wlr_scene_output_build_state(output, &clipped, &options) && clipped.buffer != NULL;
  ok &= check(clipped_built, "build ancestor-clipped capture");
  if (clipped_built) {
    uint8_t inside[4], outside[4];
    ok &= fixture_read_pixel(fixture, clipped.buffer, 4, 8, inside)
        && fixture_read_pixel(fixture, clipped.buffer, 12, 8, outside)
        && check(
              inside[1] > 250 && outside[1] < 5 && outside[2] < 5 && outside[0] < 5,
              "capture respects the underlying subtree clip"
        );
  }
  wlr_output_state_finish(&clipped);
  fx_renderer_fail_effect_capture_for_test(fixture->renderer, true);
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  const bool failure_built = wlr_scene_output_build_state(output, &state, &options) && state.buffer != NULL;
  ok &= check(failure_built, "capture failure preserves local display progress");
  if (failure_built) {
    uint8_t display[4];
    ok &= fixture_read_display_pixel(fixture, state.buffer, 8, 8, display)
        && check(display[2] > 250 && display[1] < 5, "failed capture still displays protected red locally");
    struct wlr_texture* denied = wlr_texture_from_buffer(fixture->renderer, state.buffer);
    uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4];
    ok &= check(
        denied != NULL && wlr_texture_preferred_read_format(denied) != DRM_FORMAT_INVALID,
        "protected buffer supports format discovery"
    );
    ok &= check(
        denied != NULL
            && !wlr_texture_read_pixels(
                denied,
                &(struct wlr_texture_read_pixels_options){
                    .data = pixels, .format = DRM_FORMAT_ARGB8888, .stride = TEST_WIDTH * 4
                }
            ),
        "failed capture refuses pixel reads"
    );
    struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, TEST_WIDTH, TEST_HEIGHT);
    struct wlr_render_pass* copy =
        target != NULL ? wlr_renderer_begin_buffer_pass(fixture->renderer, target, NULL) : NULL;
    ok &= check(copy != NULL && denied != NULL, "create DMA-BUF copy attempt");
    if (copy != NULL) {
      if (denied != NULL) {
        wlr_render_pass_add_texture(copy, &(struct wlr_render_texture_options){.texture = denied});
      }
      ok &= check(!wlr_render_pass_submit(copy), "failed capture refuses GPU copies");
    }
    wlr_buffer_drop(target);
    wlr_texture_destroy(denied);
  }
  wlr_output_state_finish(&state);
  fx_renderer_fail_effect_capture_for_test(fixture->renderer, false);
  ok &= check(umbrielfx_scene_node_set_capture_excluded(&protected->node, false), "remove exclusion");
  options.capture_exclusion = false;
  wlr_output_state_init(&state);
  const bool restored = wlr_scene_output_build_state(output, &state, &options) && state.buffer != NULL;
  ok &= check(restored, "restore ordinary composition");
  if (restored) {
    uint8_t capture[4];
    ok &= fixture_read_pixel(fixture, state.buffer, 8, 8, capture)
        && check(capture[2] > 250 && capture[1] < 5, "no stale excluded image after unprotecting");
    // A rule change must invalidate already-rendered output buffers before a
    // subsequent render or protocol-ready event has a chance to run.
    ok &= umbrielfx_scene_node_set_capture_excluded(&protected->node, true);
    struct wlr_texture* denied = wlr_texture_from_buffer(fixture->renderer, state.buffer);
    uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4];
    ok &= check(
        denied != NULL
            && !wlr_texture_read_pixels(
                denied,
                &(struct wlr_texture_read_pixels_options){
                    .data = pixels, .format = DRM_FORMAT_ARGB8888, .stride = TEST_WIDTH * 4
                }
            ),
        "protection immediately closes the old-buffer read path"
    );
    wlr_texture_destroy(denied);
  }
  wlr_output_state_finish(&state);
  struct wlr_scene_tree* retained = wlr_scene_tree_create(&scene->tree);
  ok &= umbrielfx_scene_node_share_capture_policy(&retained->node, &protected->node);
  ok &= umbrielfx_scene_node_set_capture_excluded(&protected->node, false);
  ok &= check(!umbrielfx_scene_node_capture_excluded(&retained->node), "retained copy follows owner policy changes");
  ok &= umbrielfx_scene_node_set_capture_excluded(&protected->node, true);
  wl_list_remove(&lower_samples.listener.link);
  wl_list_remove(&top_samples.listener.link);
  wlr_scene_node_destroy(&protected->node);
  ok &= check(
      umbrielfx_scene_node_capture_excluded(&retained->node), "retained copy remains protected after owner death"
  );
  ok &= check(umbrielfx_scene_has_capture_exclusion(scene), "retained protection keeps capture composition active");
  struct wlr_scene* other = wlr_scene_create();
  wlr_scene_node_reparent(&retained->node, &other->tree);
  ok &= check(
      umbrielfx_scene_has_capture_exclusion(other) && !umbrielfx_scene_has_capture_exclusion(scene),
      "reparenting transfers retained protection between scenes"
  );
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_scene_node_destroy(&other->tree.node);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

// With in_capture off and a capture pending, a dmabuf import of the rendered
// buffer sees the unfiltered composition while the display keeps the effect.
static bool test_capture_policy(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float blue[4] = {0, 0, 1, 1}, red[4] = {1, 0, 0, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
  struct wlr_scene_rect* window = wlr_scene_rect_create(&scene->tree, 8, 8, red);
  wlr_scene_node_set_position(&window->node, 4, 4);
  struct fx_effect_shader* program = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, "vec4 window(vec2 uv) { return vec4(0.0, 1.0, 0.0, 1.0); }", "capture-policy"
  );
  bool ok = check(program != NULL, "window program compiles");
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOW, program, &parameters);
  wlr_scene_output_set_effect_capture_policy(scene_output, false);

  const struct wlr_drm_format* format = get_render_format(fixture, DRM_FORMAT_ARGB8888);
  struct wlr_swapchain* swapchain = wlr_swapchain_create(fixture->allocator, TEST_WIDTH, TEST_HEIGHT, format);
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  struct wlr_scene_output_state_options options = {.swapchain = swapchain, .effect_capture_pending = true};
  ok &= check(
      wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL,
      "renders with a pending capture"
  );
  if (ok) {
    uint8_t display[4], captured[4];
    // The swapchain buffer holds the display composition. Read it through its framebuffer: a texture import
    // of the same buffer is exactly what the capture policy redirects.
    ok &= fixture_read_display_pixel(fixture, state.buffer, 8, 8, display)
        && check(display[1] > 250 && display[2] < 5, "the display shows the window effect");
    // A dmabuf import (what screencopy and image-copy do) resolves to the unfiltered capture.
    struct wlr_texture* import = wlr_texture_from_buffer(fixture->renderer, state.buffer);
    uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4];
    const bool imported = import != NULL
        && wlr_texture_read_pixels(
                              import,
                              &(struct wlr_texture_read_pixels_options){
                                  .data = pixels, .format = DRM_FORMAT_ARGB8888, .stride = TEST_WIDTH * 4
                              }
        );
    ok &= check(imported, "import reads");
    if (imported) {
      memcpy(captured, &pixels[(8 * TEST_WIDTH + 8) * 4], 4);
    }
    ok &= imported && check(captured[2] > 250 && captured[1] < 5, "the capture sees the plain red window");
    wlr_texture_destroy(import);
  }
  wlr_output_state_finish(&state);
  // A capture that cannot be saved leaves the frame unfiltered for display and capture alike, logged once.
  fx_renderer_fail_effect_capture_for_test(fixture->renderer, true);
  failure_logs = 0;
  failure_log_needle = "effect capture";
  wlr_log_init(WLR_DEBUG, count_failure_logs);
  for (int frame = 0; ok && frame < 2; frame++) {
    wlr_output_state_init(&state);
    scene_output_damage_whole(scene_output);
    ok &= check(
        wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL,
        "renders with a failed capture save"
    );
    if (ok) {
      uint8_t display[4], captured[4];
      ok &= fixture_read_display_pixel(fixture, state.buffer, 8, 8, display)
          && check(display[2] > 250 && display[1] < 5, "without a capture the display shows the plain window");
      ok &= fixture_read_pixel(fixture, state.buffer, 8, 8, captured)
          && check(captured[2] > 250 && captured[1] < 5, "without a capture the import sees the plain window");
    }
    wlr_output_state_finish(&state);
  }
  wlr_log_init(WLR_ERROR, NULL);
  fx_renderer_fail_effect_capture_for_test(fixture->renderer, false);
  ok &= check(failure_logs == 1, "a repeated save failure is logged once");
  // in_capture = true: the import sees the effect too.
  wlr_scene_output_set_effect_capture_policy(scene_output, true);
  wlr_output_state_init(&state);
  ok &= check(wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL, "renders again");
  if (state.buffer != NULL) {
    struct wlr_texture* import = wlr_texture_from_buffer(fixture->renderer, state.buffer);
    uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4];
    const bool imported = import != NULL
        && wlr_texture_read_pixels(
                              import,
                              &(struct wlr_texture_read_pixels_options){
                                  .data = pixels, .format = DRM_FORMAT_ARGB8888, .stride = TEST_WIDTH * 4
                              }
        );
    ok &= check(imported, "import reads");
    ok &= imported
        && check(pixels[(8 * TEST_WIDTH + 8) * 4 + 1] > 250, "with in_capture the capture includes the effect");
    wlr_texture_destroy(import);
  }
  wlr_output_state_finish(&state);
  wlr_swapchain_destroy(swapchain);
  fx_effect_shader_unref(program);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// Feedback history is keyed by composition role: the unfiltered capture pass
// never reads or advances the display's history, and a role without history
// yet reads its own current input.
static bool test_capture_feedback(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, blue[4] = {0, 0, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  struct wlr_scene_rect* window = wlr_scene_rect_create(&scene->tree, 8, 8, blue);
  wlr_scene_node_set_position(&window->node, 4, 4);
  // Each frame adds 0.25 red to the previous result and moves the previous blue into green; the first
  // frame sees its input as the previous result.
  struct fx_effect_shader* accumulate = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION,
      "vec4 animation(vec2 uv) { vec4 p = umbriel_sample_previous(uv); "
      "return vec4(min(p.r + 0.25, 1.0), p.b, umbriel_sample(uv).b, 1.0); }",
      "accumulate"
  );
  struct fx_effect_shader* green = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, "vec4 window(vec2 uv) { return vec4(0.0, 1.0, 0.0, 1.0); }", "green"
  );
  bool ok = check(accumulate != NULL && green != NULL, "programs compile");
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1, .transition_id = 7};
  wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOW, green, &parameters);
  wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOWS_IN, accumulate, &parameters);
  wlr_scene_output_set_effect_capture_policy(scene_output, false);
  const struct wlr_drm_format* format = get_render_format(fixture, DRM_FORMAT_ARGB8888);
  struct wlr_swapchain* swapchain = wlr_swapchain_create(fixture->allocator, TEST_WIDTH, TEST_HEIGHT, format);
  uint8_t display[4], captured[4];
  uint8_t pixels[TEST_WIDTH * TEST_HEIGHT * 4];
  // Holding frame 1's buffer makes frame 2 render into another one.
  struct wlr_buffer* held = NULL;
  for (int frame = 0; frame < 3; frame++) {
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    // Frames 0 and 1 have a capture pending; frame 2 does not.
    struct wlr_scene_output_state_options options = {.swapchain = swapchain, .effect_capture_pending = frame < 2};
    scene_output_damage_whole(scene_output);
    ok &= check(wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL, "renders");
    if (!ok) {
      wlr_output_state_finish(&state);
      break;
    }
    const bool shown = fixture_read_display_pixel(fixture, state.buffer, 8, 8, display);
    if (frame < 2) {
      struct wlr_texture* import = wlr_texture_from_buffer(fixture->renderer, state.buffer);
      const bool imported = import != NULL
          && wlr_texture_read_pixels(
                                import,
                                &(struct wlr_texture_read_pixels_options){
                                    .data = pixels, .format = DRM_FORMAT_ARGB8888, .stride = TEST_WIDTH * 4
                                }
          );
      ok &= check(imported, "import reads");
      wlr_texture_destroy(import);
      if (imported) {
        memcpy(captured, &pixels[(8 * TEST_WIDTH + 8) * 4], 4);
        // Capture role: first frame red 0.25 (fallback to its own input), second 0.5; blue from the plain client.
        ok &= check(captured[0] > 250, "the capture role sees the plain client");
        // Green is the previous blue: the capture's own (blue client), never the display's (green client).
        ok &= check(captured[1] > 250, "the capture role reads only its own history");
        ok &= check(
            captured[2] > 52 + 64 * frame && captured[2] < 76 + 64 * frame, "the capture role accumulates on its own"
        );
      }
    }
    // Display role: red grows by 0.25 per frame regardless of captures, and the window is green underneath (blue 0).
    const int expected = 64 * (frame + 1);
    ok &= shown
        && check(
              display[2] > expected - 12 && display[2] < expected + 12, "the display role accumulates once per frame"
        );
    ok &= shown && check(display[0] < 5, "the display role never sees the capture's plain client");
    if (frame == 1) {
      held = wlr_buffer_lock(state.buffer);
    }
    wlr_output_state_finish(&state);
  }
  // The capture ended with frame 2: no swapchain buffer keeps a copy.
  struct fx_framebuffer* framebuffer;
  wl_list_for_each(framebuffer, &fx_get_renderer(fixture->renderer)->buffers, link) {
    ok &= check(framebuffer->effect_capture_buffer == NULL, "no capture buffer outlives the capture");
  }
  if (held != NULL) {
    wlr_buffer_unlock(held);
  }
  wlr_swapchain_destroy(swapchain);
  fx_effect_shader_unref(accumulate);
  fx_effect_shader_unref(green);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// With freeze_history set, feedback history captures frame 0 and retains it
// across subsequent frames of the same transition_id without overwriting it.
static bool test_freeze_history(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, red[4] = {1, 0, 0, 1}, blue[4] = {0, 0, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  struct wlr_scene_rect* window = wlr_scene_rect_create(&scene->tree, 8, 8, red);
  wlr_scene_node_set_position(&window->node, 4, 4);
  struct fx_effect_shader* crossfade = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION,
      "vec4 animation(vec2 uv) { return mix(umbriel_sample_previous(uv), umbriel_sample(uv), "
      "umbriel_clamped_progress); }",
      "freeze-crossfade"
  );
  bool ok = check(crossfade != NULL, "crossfade program compiles");
  struct fx_animation_parameters parameters = {
      .progress = 0.0F,
      .linear_progress = 0.0F,
      .direction = 1.0F,
      .transition_id = 19,
      .freeze_history = true,
  };
  wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOWS_RESIZE, crossfade, &parameters);
  const struct wlr_drm_format* format = get_render_format(fixture, DRM_FORMAT_ARGB8888);
  struct wlr_swapchain* swapchain = wlr_swapchain_create(fixture->allocator, TEST_WIDTH, TEST_HEIGHT, format);
  uint8_t pixel[4];

  // Frame 0: captures the initial red window into frozen history.
  {
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    struct wlr_scene_output_state_options options = {.swapchain = swapchain};
    scene_output_damage_whole(scene_output);
    ok &=
        check(wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL, "frame 0 renders");
    if (ok) {
      ok &= fixture_read_display_pixel(fixture, state.buffer, 8, 8, pixel);
      ok &= check(pixel[2] > 250 && pixel[0] < 5, "frame 0 outputs initial red");
    }
    wlr_output_state_finish(&state);
  }

  // Switch the live window to blue and render two frames at progress 0.5 and 0.25.
  // If history were overwritten on frame 1, frame 2 would see blended purple instead of pure red.
  wlr_scene_rect_set_color(window, blue);
  const float steps[2] = {0.5F, 0.25F};
  for (int i = 0; i < 2; i++) {
    parameters.progress = steps[i];
    parameters.linear_progress = steps[i];
    wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOWS_RESIZE, crossfade, &parameters);
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    struct wlr_scene_output_state_options options = {.swapchain = swapchain};
    scene_output_damage_whole(scene_output);
    ok &= check(wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL, "blend renders");
    if (ok) {
      ok &= fixture_read_display_pixel(fixture, state.buffer, 8, 8, pixel);
      const int expected_red = (int)((1.0F - steps[i]) * 255.0F);
      const int expected_blue = (int)(steps[i] * 255.0F);
      ok &= check(
          pixel[2] > expected_red - 12
              && pixel[2] < expected_red + 12
              && pixel[0] > expected_blue - 12
              && pixel[0] < expected_blue + 12,
          "frozen history stays at frame 0 across subsequent frames"
      );
    }
    wlr_output_state_finish(&state);
  }

  wlr_swapchain_destroy(swapchain);
  fx_effect_shader_unref(crossfade);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// The capture is encoded like what an import reads without one: the plain
// frame, the transformed frame, or the SDR view of a transformed output.
static bool test_capture_policy_encoding(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float half_blue[4] = {0, 0, 0.5f, 1}, red[4] = {1, 0, 0, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, half_blue);
  struct wlr_scene_rect* window = wlr_scene_rect_create(&scene->tree, 8, 8, red);
  wlr_scene_node_set_position(&window->node, 4, 4);
  struct fx_effect_shader* program = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, "vec4 window(vec2 uv) { return vec4(0.0, 1.0, 0.0, 1.0); }",
      "capture-policy-encoding"
  );
  struct wlr_color_transform* transform =
      wlr_color_transform_init_linear_to_inverse_eotf(WLR_COLOR_TRANSFER_FUNCTION_SRGB);
  const struct wlr_drm_format* format = get_render_format(fixture, DRM_FORMAT_ARGB8888);
  struct wlr_swapchain* swapchain = wlr_swapchain_create(fixture->allocator, TEST_WIDTH, TEST_HEIGHT, format);
  bool ok = check(program != NULL && transform != NULL && swapchain != NULL, "program, transform and swapchain");
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOW, program, &parameters);
  // A second window swaps red and blue in place: its half red must come back as half blue, not decoded twice.
  const float half_red[4] = {0.5f, 0, 0, 1};
  struct wlr_scene_rect* swapped = wlr_scene_rect_create(&scene->tree, 3, 3, half_red);
  wlr_scene_node_set_position(&swapped->node, 13, 13);
  struct fx_effect_shader* swap = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, kSources[FX_EFFECT_WINDOW], "capture-policy-encoding-swap"
  );
  ok &= check(swap != NULL, "swap program");
  wlr_scene_node_set_animation(&swapped->node, FX_SLOT_WINDOW, swap, &parameters);
  // Mode 0 renders without a transform, 1 with one, 2 with one and the SDR view.
  for (int mode = 0; ok && mode < 3; mode++) {
    uint8_t backgrounds[2][4];
    // Frame 0 has a capture pending; frame 1 does not, so its import reads the usual view.
    for (int frame = 0; ok && frame < 2; frame++) {
      struct wlr_output_state state;
      wlr_output_state_init(&state);
      struct wlr_scene_output_state_options options = {
          .swapchain = swapchain,
          .color_transform = mode > 0 ? transform : NULL,
          .capture_sdr = mode == 2,
          .effect_capture_pending = frame == 0
      };
      scene_output_damage_whole(scene_output);
      ok &= check(wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL, "renders");
      if (ok) {
        ok &= fixture_read_pixel(fixture, state.buffer, 1, 1, backgrounds[frame]);
      }
      if (ok && frame == 0) {
        uint8_t display[4], captured[4];
        ok &= fixture_read_display_pixel(fixture, state.buffer, 8, 8, display)
            && check(display[1] > 250 && display[2] < 5, "the display shows the window effect");
        ok &= fixture_read_pixel(fixture, state.buffer, 8, 8, captured)
            && check(captured[2] > 250 && captured[1] < 5, "the capture sees the plain red window");
      }
      if (ok && frame == 0 && mode == 1) {
        uint8_t display[4];
        ok &= fixture_read_display_pixel(fixture, state.buffer, 14, 14, display)
            && check(
                  display[0] > 122 && display[0] < 134 && display[2] < 5,
                  "an in-place swap under a colour transform keeps the encoding"
            );
      }
      wlr_output_state_finish(&state);
    }
    ok = ok && check(abs(backgrounds[0][0] - backgrounds[1][0]) <= 2, "the capture is encoded like the usual view");
  }
  wlr_swapchain_destroy(swapchain);
  wlr_color_transform_unref(transform);
  fx_effect_shader_unref(swap);
  fx_effect_shader_unref(program);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// Feedback window and border programs keep their history through frames whose
// damage misses their boxes: each run adds 1/16 red to its previous result.
static bool test_in_place_feedback(struct fixture* fixture) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct fx_effect_shader* feedback = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW,
      "vec4 window(vec2 uv) { return vec4(min(umbriel_sample_previous(uv).r + 0.0625, 1.0), 0.0, 0.0, 1.0); }",
      "feedback"
  );
  struct fx_effect_shader* border_feedback = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_BORDER,
      "vec4 border(vec2 uv) { return vec4(min(umbriel_sample_previous(uv).r + 0.0625, 1.0), 0.0, 0.0, 1.0); }",
      "border-feedback"
  );
  if (!check(swapchain != NULL && feedback != NULL && border_feedback != NULL, "swapchain and feedback programs")) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(feedback);
    fx_effect_shader_unref(border_feedback);
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1}, grey[4] = {0.5f, 0.5f, 0.5f, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  struct wlr_scene_rect* window = wlr_scene_rect_create(&scene->tree, 6, 6, black);
  wlr_scene_node_set_position(&window->node, 2, 2);
  struct wlr_scene_rect* elsewhere = wlr_scene_rect_create(&scene->tree, 2, 2, white);
  wlr_scene_node_set_position(&elsewhere->node, 12, 12);
  struct wlr_scene_rect* framed = wlr_scene_rect_create(&scene->tree, 2, 6, black);
  wlr_scene_node_set_position(&framed->node, 9, 2);
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOW, feedback, &parameters);
  wlr_scene_node_set_animation(&framed->node, FX_SLOT_BORDER_EFFECT, border_feedback, &parameters);
  // Four whole-damage runs: 4/16 red.
  bool ok = warm_up(scene_output, swapchain);
  wlr_scene_rect_set_color(elsewhere, grey);
  ok &= frame_damage_is(scene_output, swapchain, 12, 12, 14, 14, "the change damages only its own rect");
  scene_output_damage_whole(scene_output);
  struct wlr_output_state state;
  struct wlr_buffer* buffer = render_frame(scene_output, swapchain, &state);
  ok &= check(buffer != NULL, "whole-damage frame");
  if (buffer != NULL) {
    static const int probes[][2] = {{5, 5}, {10, 5}};
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
      uint8_t pixel[4];
      if (!fixture_read_pixel(fixture, buffer, probes[i][0], probes[i][1], pixel)) {
        ok = false;
        continue;
      }
      if (pixel[2] < 72 || pixel[2] > 88) {
        fprintf(stderr, "  red %d at (%d,%d), expected 80\n", pixel[2], probes[i][0], probes[i][1]);
      }
      ok &= check(pixel[2] >= 72 && pixel[2] <= 88, "the fifth run reads the fourth run's result");
    }
    wlr_buffer_unlock(buffer);
  }
  wlr_output_state_finish(&state);
  fx_effect_shader_unref(feedback);
  fx_effect_shader_unref(border_feedback);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

// A transient slot's history covers its drawn box: each run adds 1/16 red to the previous result, margin included.
static bool test_expand_feedback(struct fixture* fixture) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct fx_effect_shader* feedback = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_ANIMATION,
      "vec4 animation(vec2 uv) { return vec4(min(umbriel_sample_previous(uv).r + 0.0625, 1.0), 0.0, 0.0, 1.0); }",
      "expand-feedback"
  );
  if (!check(swapchain != NULL && feedback != NULL, "swapchain and expand feedback program")) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(feedback);
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1};
  struct wlr_scene_rect* rect = wlr_scene_rect_create(&scene->tree, 4, 4, black);
  wlr_scene_node_set_position(&rect->node, 6, 6);
  struct fx_animation_parameters parameters = {
      .progress = 1, .linear_progress = 1, .direction = 1, .transition_id = 1, .expand = 2
  };
  wlr_scene_node_set_animation(&rect->node, FX_SLOT_DRAG, feedback, &parameters);
  // Four warm-up runs and a fifth: 5/16 red over the drawn box (4,4)-(12,12).
  bool ok = warm_up(scene_output, swapchain);
  struct wlr_output_state state;
  struct wlr_buffer* buffer = render_frame(scene_output, swapchain, &state);
  ok &= check(buffer != NULL, "fifth frame");
  if (buffer != NULL) {
    static const int probes[][2] = {{8, 8}, {4, 4}, {11, 8}};
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
      uint8_t pixel[4];
      if (!fixture_read_pixel(fixture, buffer, probes[i][0], probes[i][1], pixel)) {
        ok = false;
        continue;
      }
      if (pixel[2] < 72 || pixel[2] > 88) {
        fprintf(stderr, "  red %d at (%d,%d), expected 80\n", pixel[2], probes[i][0], probes[i][1]);
      }
      ok &= check(pixel[2] >= 72 && pixel[2] <= 88, "the fifth run reads the fourth run's result at its texel");
    }
    wlr_buffer_unlock(buffer);
  }
  wlr_output_state_finish(&state);
  fx_effect_shader_unref(feedback);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

static bool capture_saved(struct fixture* fixture) {
  struct fx_framebuffer* framebuffer;
  wl_list_for_each(framebuffer, &fx_get_renderer(fixture->renderer)->buffers, link) {
    if (framebuffer->effect_capture_buffer != NULL) {
      return true;
    }
  }
  return false;
}

// With a capture pending, only a visible window or overlay slot composes the
// frame a second time: a border effect stays in captures.
static bool test_capture_composition(struct fixture* fixture) {
  struct wlr_swapchain* swapchain = create_swapchain(fixture);
  struct fx_effect_shader* border = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_BORDER, kSources[FX_EFFECT_BORDER], "capture-composition-border"
  );
  struct fx_effect_shader* window_program = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, kSources[FX_EFFECT_WINDOW], "capture-composition-window"
  );
  if (!check(swapchain != NULL && border != NULL && window_program != NULL, "swapchain and programs")) {
    wlr_swapchain_destroy(swapchain);
    fx_effect_shader_unref(border);
    fx_effect_shader_unref(window_program);
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1}, grey[4] = {0.5f, 0.5f, 0.5f, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, black);
  struct wlr_scene_rect* framed = wlr_scene_rect_create(&scene->tree, 4, 4, white);
  wlr_scene_node_set_position(&framed->node, 2, 2);
  struct wlr_scene_rect* elsewhere = wlr_scene_rect_create(&scene->tree, 2, 2, white);
  wlr_scene_node_set_position(&elsewhere->node, 12, 12);
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  wlr_scene_node_set_animation(&framed->node, FX_SLOT_BORDER_EFFECT, border, &parameters);
  wlr_scene_output_set_effect_capture_policy(scene_output, false);
  bool ok = warm_up(scene_output, swapchain);
  // Border only: one composition, so the frame keeps its own damage and saves no capture.
  wlr_scene_rect_set_color(elsewhere, grey);
  struct wlr_output_state state;
  struct wlr_buffer* buffer = render_frame_pending(scene_output, swapchain, true, &state);
  const pixman_box32_t* extents = pixman_region32_extents(&state.damage);
  ok &= check(buffer != NULL, "border-only frame with a capture pending");
  if (extents->x1 != 12 || extents->y1 != 12 || extents->x2 != 14 || extents->y2 != 14) {
    fprintf(stderr, "  damage (%d,%d)-(%d,%d)\n", extents->x1, extents->y1, extents->x2, extents->y2);
  }
  ok &= check(
      extents->x1 == 12 && extents->y1 == 12 && extents->x2 == 14 && extents->y2 == 14,
      "a border-only frame keeps its own damage"
  );
  ok &= check(!capture_saved(fixture), "a border-only frame saves no unfiltered capture");
  if (buffer != NULL) {
    wlr_buffer_unlock(buffer);
  }
  wlr_output_state_finish(&state);
  // A window slot: the unfiltered composition runs and its capture is saved.
  wlr_scene_node_set_animation(&framed->node, FX_SLOT_WINDOW, window_program, &parameters);
  buffer = render_frame_pending(scene_output, swapchain, true, &state);
  ok &= check(buffer != NULL, "window frame with a capture pending");
  ok &= check(capture_saved(fixture), "a window slot saves the unfiltered capture");
  if (buffer != NULL) {
    wlr_buffer_unlock(buffer);
  }
  wlr_output_state_finish(&state);
  fx_effect_shader_unref(border);
  fx_effect_shader_unref(window_program);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_swapchain_destroy(swapchain);
  return ok;
}

// Renders one whole-damage frame at `scale` and `transform` and returns the locked buffer.
static struct wlr_buffer* render_transformed(
    struct fixture* fixture, struct wlr_scene_output* scene_output, float scale, enum wl_output_transform transform
) {
  const struct wlr_drm_format* format = get_render_format(fixture, DRM_FORMAT_ARGB8888);
  struct wlr_swapchain* swapchain =
      format != NULL ? wlr_swapchain_create(fixture->allocator, TEST_WIDTH, TEST_HEIGHT, format) : NULL;
  if (swapchain == NULL) {
    return NULL;
  }
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  wlr_output_state_set_scale(&state, scale);
  wlr_output_state_set_transform(&state, transform);
  scene_output_damage_whole(scene_output);
  struct wlr_scene_output_state_options options = {.swapchain = swapchain};
  struct wlr_buffer* rendered = NULL;
  if (wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL) {
    rendered = wlr_buffer_lock(state.buffer);
  }
  wlr_output_state_finish(&state);
  wlr_swapchain_destroy(swapchain);
  return rendered;
}

// Reads the buffer pixel holding logical point (x, y) at scale 2 on a square output.
static bool read_logical(
    struct fixture* fixture, struct wlr_buffer* buffer, enum wl_output_transform transform, float x, float y,
    uint8_t out[4]
) {
  struct wlr_box box = {.x = (int)(x * 2), .y = (int)(y * 2), .width = 1, .height = 1};
  wlr_box_transform(&box, &box, wlr_output_transform_invert(transform), TEST_WIDTH, TEST_HEIGHT);
  return fixture_read_pixel(fixture, buffer, box.x, box.y, out);
}

static bool is_colour(const uint8_t pixel[4], int red, int green, int blue, const char* message) {
  const bool ok = abs(pixel[2] - red) < 6 && abs(pixel[1] - green) < 6 && abs(pixel[0] - blue) < 6;
  if (!ok) {
    fprintf(stderr, "  rgb (%d,%d,%d), expected (%d,%d,%d)\n", pixel[2], pixel[1], pixel[0], red, green, blue);
  }
  return check(ok, message);
}

// A 7.5 pixel popup rasterizes to 8 pixels at any offset. A two-pixel
// outline with a distinct inner corner catches both cropping and repeated rows.
static bool test_fractional_viewport(struct fixture* fixture) {
  struct wlr_buffer* content = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, 8, 8);
  struct wlr_render_pass* pass =
      content != NULL ? wlr_renderer_begin_buffer_pass(fixture->renderer, content, NULL) : NULL;
  if (pass != NULL) {
    wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){.box = {0, 0, 8, 8}, .color = {.g = 1, .a = 1}});
    wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){.box = {2, 2, 4, 4}, .color = {.b = 1, .a = 1}});
    wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){.box = {6, 6, 1, 1}, .color = {.r = 1, .a = 1}});
  }
  if (!check(pass != NULL && wlr_render_pass_submit(pass), "fractional popup source")) {
    wlr_buffer_drop(content);
    return false;
  }

  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  struct wlr_scene_buffer* buffer = wlr_scene_buffer_create(&scene->tree, content);
  buffer->independent_size = true;
  wlr_scene_buffer_set_source_box(buffer, &(struct wlr_fbox){0, 0, 8, 8});
  pixman_region32_t damage;
  pixman_region32_init_rect(&damage, 7, 7, 1, 1);
  bool ok = true;
  for (int rotated = 0; rotated < 2; ++rotated) {
    const enum wl_output_transform transform = rotated ? WL_OUTPUT_TRANSFORM_90 : WL_OUTPUT_TRANSFORM_NORMAL;
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    wlr_output_state_set_scale(&state, 1.25f);
    wlr_output_state_set_transform(&state, transform);
    ok &= check(wlr_output_commit_state(fixture->output, &state), "fractional popup output");
    wlr_output_state_finish(&state);
    wlr_scene_buffer_set_dest_size(buffer, 6, 6);
    const struct {
      int offset, pixel;
    } positions[] = {{0, 0}, {2, 3}, {6, 8}};
    for (size_t i = 0; i < sizeof(positions) / sizeof(positions[0]); ++i) {
      const int origin = positions[i].pixel;
      wlr_scene_node_set_position(&buffer->node, positions[i].offset, positions[i].offset);
      struct wlr_buffer* frame = render_transformed(fixture, output, 1.25f, transform);
      uint8_t pixels[TEST_HEIGHT][TEST_WIDTH][4];
      const bool read = frame != NULL && read_buffer(fixture, frame, DRM_FORMAT_ARGB8888, TEST_WIDTH * 4, pixels);
      wlr_buffer_unlock(frame);
      if (!check(read, "fractional popup frame")) {
        ok = false;
        break;
      }
      for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
          struct wlr_box at = {origin + x, origin + y, 1, 1};
          wlr_box_transform(&at, &at, wlr_output_transform_invert(transform), TEST_WIDTH, TEST_HEIGHT);
          const bool corner = x == 6 && y == 6;
          const bool center = x >= 2 && x < 6 && y >= 2 && y < 6;
          ok &= is_colour(
              pixels[at.y][at.x], corner ? 255 : 0, !corner && !center ? 255 : 0, center ? 255 : 0,
              "popup keeps every source pixel"
          );
        }
      }
      pixman_region32_clear(&output->pending_commit_damage);
      wlr_scene_buffer_set_buffer_with_damage(buffer, content, &damage);
      struct wlr_box corner = {origin + 7, origin + 7, 1, 1};
      wlr_box_transform(&corner, &corner, wlr_output_transform_invert(transform), TEST_WIDTH, TEST_HEIGHT);
      ok &= check(
          pixman_region32_contains_point(&output->pending_commit_damage, corner.x, corner.y, NULL),
          "popup damage reaches the final pixel"
      );
    }
  }
  pixman_region32_fini(&damage);
  wlr_buffer_drop(content);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

// An in-place window at scale 2: the mask edge is one buffer pixel wide, and a
// buffer's corner box (the window's content inside client-side margins) is the
// shaped rectangle, also on a rotated output.
static bool test_in_place_shape(struct fixture* fixture) {
  // Mirrors the rectangle horizontally and swaps red and blue: red content turns blue, the blue desktop red.
  struct fx_effect_shader* program = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW,
      "vec4 window(vec2 uv) { return umbriel_sample(vec2(1.0 - uv.x, uv.y)).bgra; }", "in-place-shape"
  );
  struct wlr_buffer* content = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, 16, 12);
  struct wlr_render_pass* pass =
      content != NULL ? wlr_renderer_begin_buffer_pass(fixture->renderer, content, NULL) : NULL;
  if (pass != NULL) {
    wlr_render_pass_add_rect(
        pass, &(struct wlr_render_rect_options){.box = {.width = 16, .height = 12}, .color = {.r = 1, .a = 1}}
    );
  }
  bool ok = check(program != NULL && pass != NULL && wlr_render_pass_submit(pass), "program and content buffer");
  if (!ok) {
    wlr_buffer_drop(content);
    fx_effect_shader_unref(program);
    return false;
  }
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  const float blue[4] = {0, 0, 1, 1}, red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1};

  // A plain 4x4 window at (2,2): buffer pixels 4..11. Every edge pixel matches the interior.
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  wlr_scene_rect_create(&scene->tree, 8, 8, blue);
  struct wlr_scene_rect* plain = wlr_scene_rect_create(&scene->tree, 4, 4, red);
  wlr_scene_node_set_position(&plain->node, 2, 2);
  wlr_scene_node_set_animation(&plain->node, FX_SLOT_WINDOW, program, &parameters);
  struct wlr_buffer* rendered = render_transformed(fixture, scene_output, 2, WL_OUTPUT_TRANSFORM_NORMAL);
  ok &= check(rendered != NULL, "scale-2 frame");
  if (rendered != NULL) {
    static const int probes[][2] = {{8, 8}, {4, 8}, {11, 8}, {8, 4}, {8, 11}};
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
      uint8_t pixel[4];
      ok &= fixture_read_pixel(fixture, rendered, probes[i][0], probes[i][1], pixel)
          && is_colour(pixel, 0, 0, 255, "the outermost buffer pixels are fully in the mask");
    }
    wlr_buffer_unlock(rendered);
  }
  wlr_scene_node_destroy(&scene->tree.node);

  // A surface tree at (0,1) whose 8x6 buffer has a one-pixel margin around its 6x4 content box, rounded by 2,
  // with a green marker in the content's left column. Logical coordinates; the output is 8x8 at scale 2.
  for (int rotated = 0; rotated < 2; rotated++) {
    const enum wl_output_transform transform = rotated ? WL_OUTPUT_TRANSFORM_90 : WL_OUTPUT_TRANSFORM_NORMAL;
    scene = wlr_scene_create();
    scene_output = wlr_scene_output_create(scene, fixture->output);
    wlr_scene_rect_create(&scene->tree, 8, 8, blue);
    struct wlr_scene_tree* surface = wlr_scene_tree_create(&scene->tree);
    wlr_scene_node_set_position(&surface->node, 0, 1);
    struct wlr_scene_buffer* buffer = wlr_scene_buffer_create(surface, content);
    wlr_scene_buffer_set_dest_size(buffer, 8, 6);
    wlr_scene_buffer_set_corner_radii(buffer, corner_radii_all(2));
    wlr_scene_buffer_set_corner_box(buffer, &(struct wlr_box){1, 1, 6, 4});
    struct wlr_scene_rect* marker = wlr_scene_rect_create(surface, 1, 2, green);
    wlr_scene_node_set_position(&marker->node, 1, 2);
    wlr_scene_node_set_animation(&surface->node, FX_SLOT_WINDOW, program, &parameters);
    rendered = render_transformed(fixture, scene_output, 2, transform);
    ok &= check(rendered != NULL, rotated ? "rotated frame" : "margin frame");
    if (rendered != NULL) {
      uint8_t pixel[4];
      ok &= read_logical(fixture, rendered, transform, 6.25f, 4.25f, pixel)
          && is_colour(pixel, 0, 255, 0, "the marker is mirrored across the content box");
      ok &= read_logical(fixture, rendered, transform, 1.75f, 4.25f, pixel)
          && is_colour(pixel, 0, 0, 255, "the marker's own column shows the mirrored content");
      ok &= read_logical(fixture, rendered, transform, 0.25f, 4.25f, pixel)
          && is_colour(pixel, 0, 0, 255, "the side margin keeps the desktop");
      ok &= read_logical(fixture, rendered, transform, 4.25f, 1.25f, pixel)
          && is_colour(pixel, 0, 0, 255, "the top margin keeps the desktop");
      ok &= read_logical(fixture, rendered, transform, 1.25f, 2.25f, pixel)
          && is_colour(pixel, 0, 0, 255, "the content box's rounded corner keeps the desktop");
      ok &= read_logical(fixture, rendered, transform, 4.25f, 2.25f, pixel)
          && is_colour(pixel, 0, 0, 255, "the content's top row is fully in the mask");
      wlr_buffer_unlock(rendered);
    }
    wlr_scene_node_destroy(&scene->tree.node);
  }

  // A corner box larger than the node bounds (a client buffer lagging a resize): the
  // intersection cuts the box's right and bottom edges, so only its bottom-right corner
  // must lose its mask radius.
  struct fx_effect_shader* paint = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW, "vec4 window(vec2 uv) { return vec4(1.0, 0.0, 1.0, 1.0); }",
      "in-place-shape-paint"
  );
  ok &= check(paint != NULL, "paint program compiles");
  if (paint != NULL) {
    scene = wlr_scene_create();
    scene_output = wlr_scene_output_create(scene, fixture->output);
    wlr_scene_rect_create(&scene->tree, 8, 8, blue);
    struct wlr_scene_tree* surface = wlr_scene_tree_create(&scene->tree);
    wlr_scene_node_set_position(&surface->node, 0, 1);
    struct wlr_scene_buffer* buffer = wlr_scene_buffer_create(surface, content);
    wlr_scene_buffer_set_dest_size(buffer, 8, 6);
    wlr_scene_buffer_set_corner_radii(buffer, corner_radii_all(2));
    // Node bounds are the buffer's own dest box, (0,1,8,6): this corner box, (1,2,11,8) once
    // positioned, is cut on the right and bottom, well past the buffer's own (uncut) rounded
    // corner, so the two corners' arcs do not overlap.
    wlr_scene_buffer_set_corner_box(buffer, &(struct wlr_box){1, 1, 10, 6});
    wlr_scene_node_set_animation(&surface->node, FX_SLOT_WINDOW, paint, &parameters);
    rendered = render_transformed(fixture, scene_output, 2, WL_OUTPUT_TRANSFORM_NORMAL);
    ok &= check(rendered != NULL, "cut-corner frame");
    if (rendered != NULL) {
      uint8_t pixel[4];
      ok &= read_logical(fixture, rendered, WL_OUTPUT_TRANSFORM_NORMAL, 7.9f, 6.8f, pixel)
          && is_colour(pixel, 255, 0, 255, "the node-bounds-cut corner is fully shaded");
      wlr_buffer_unlock(rendered);
    }
    wlr_scene_node_destroy(&scene->tree.node);
    // The buffer has its own correction below the animated tree. Probe both mask
    // edges at physical resolution, including a rotated output.
    for (int rotated = 0; rotated < 2; ++rotated) {
      const enum wl_output_transform transform = rotated ? WL_OUTPUT_TRANSFORM_90 : WL_OUTPUT_TRANSFORM_NORMAL;
      scene = wlr_scene_create();
      scene_output = wlr_scene_output_create(scene, fixture->output);
      wlr_scene_output_set_position(scene_output, 100, -20);
      struct wlr_scene_tree* root = wlr_scene_tree_create(&scene->tree);
      wlr_scene_node_set_position(&root->node, 100, -20);
      wlr_scene_rect_create(root, 12, 12, blue);
      struct wlr_scene_tree* surface = wlr_scene_tree_create(root);
      wlr_scene_node_set_position(&surface->node, 2, 1);
      ok &= wlr_scene_node_set_fractional_transform(&surface->node, 0.2, 0.2, 1, 1);
      struct wlr_scene_buffer* buffer = wlr_scene_buffer_create(surface, content);
      wlr_scene_buffer_set_dest_size(buffer, 6, 4);
      wlr_scene_buffer_set_corner_radii(buffer, corner_radii_all(1));
      wlr_scene_buffer_set_corner_box(buffer, &(struct wlr_box){1, 1, 4, 2});
      ok &= wlr_scene_node_set_fractional_transform(&buffer->node, 0.2, 0.2, 1.2, 1.25);
      wlr_scene_node_set_animation(&surface->node, FX_SLOT_WINDOW, paint, &parameters);
      rendered = render_transformed(fixture, scene_output, 1.5f, transform);
      ok &= check(rendered != NULL, "fractional in-place mask frame");
      if (rendered != NULL) {
        for (int x = 4; x <= 13; ++x) {
          struct wlr_box probe = {x, 6, 1, 1};
          wlr_box_transform(&probe, &probe, wlr_output_transform_invert(transform), TEST_WIDTH, TEST_HEIGHT);
          const bool inside = x >= 5 && x < 13;
          uint8_t pixel[4];
          ok &= fixture_read_display_pixel(fixture, rendered, probe.x, probe.y, pixel)
              && is_colour(pixel, inside ? 255 : 0, 0, 255, "fractional mask follows the content's physical edges");
        }
        wlr_buffer_unlock(rendered);
      }
      wlr_scene_node_destroy(&scene->tree.node);
    }
    fx_effect_shader_unref(paint);
  }
  wlr_buffer_drop(content);
  fx_effect_shader_unref(program);
  return ok;
}

// Exercise dynamic sampling of every entry, interpolation and clamps.
static bool test_audio_spectrum(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  const float white[4] = {1, 1, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, white);
  struct fx_effect_shader* shader = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_SCREEN,
      "vec4 screen(vec2 uv) {"
      "  float index = floor(uv.x * 16.0) + floor(uv.y * 16.0) * 16.0 - 1.0;"
      "  return vec4(umbriel_audio_spectrum(index / 63.0),"
      "              umbriel_audio_spectrum((index + 0.5) / 63.0), umbriel_audio_available(), 1.0); }",
      "audio-spectrum"
  );
  bool ok = check(shader != NULL, "dynamic spectrum helper compiles");
  wlr_scene_output_set_screen_effect(output, shader, NULL);
  float audio[FX_AUDIO_VALUES] = {[FX_AUDIO_BANDS] = 1};
  for (unsigned i = 0; i < FX_AUDIO_BANDS; ++i) {
    audio[i] = (float)(i % 7) / 6.0f;
  }
  wlr_scene_output_set_effect_audio(output, audio);
  struct wlr_buffer* buffer = render_transformed(fixture, output, 1, WL_OUTPUT_TRANSFORM_NORMAL);
  ok &= check(buffer != NULL, "spectrum draws");
  if (buffer != NULL) {
    for (int i = 0; i < FX_AUDIO_BANDS + 2; ++i) {
      int low = i == 0 ? 0 : i - 1;
      if (low >= FX_AUDIO_BANDS) {
        low = FX_AUDIO_BANDS - 1;
      }
      int high = i < FX_AUDIO_BANDS ? i : FX_AUDIO_BANDS - 1;
      float interpolated = i == 0 ? audio[0] : (audio[low] + audio[high]) * 0.5f;
      uint8_t pixel[4];
      ok &= fixture_read_pixel(fixture, buffer, i % TEST_WIDTH, i / TEST_WIDTH, pixel)
          && check(
                abs(pixel[2] - (int)lroundf(audio[low] * 255.0f)) < 3
                    && abs(pixel[1] - (int)lroundf(interpolated * 255.0f)) < 3
                    && pixel[0] > 250,
                "all bands interpolate and clamp in order"
          );
    }
    wlr_buffer_unlock(buffer);
  }
  wlr_scene_node_destroy(&scene->tree.node);
  fx_effect_shader_unref(shader);
  return ok;
}

static bool test_corner_shape(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, fixture->output);
  const float blue[4] = {0, 0, 1, 1};
  const float red[4] = {1, 0, 0, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
  struct wlr_scene_rect* rect = wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, red);

  // r = 4 is a quarter of the side, fully smooth. The smooth curve meets the circle on the diagonal but leaves the
  // straight edge earlier, so (0, 2) and (0, 3) are less covered than under the circle.
  wlr_scene_rect_set_corner_radius(rect, TEST_WIDTH / 4);
  uint8_t smooth[3][4] = {0}, circular[3][4] = {0};
  struct wlr_buffer* smooth_buf = render_transformed(fixture, output, 1, WL_OUTPUT_TRANSFORM_NORMAL);
  bool ok = check(smooth_buf != NULL, "smooth corner frame renders");
  if (smooth_buf != NULL) {
    ok &= fixture_read_pixel(fixture, smooth_buf, 1, 1, smooth[0])
        && fixture_read_pixel(fixture, smooth_buf, 0, 2, smooth[1])
        && fixture_read_pixel(fixture, smooth_buf, 0, 3, smooth[2]);
    wlr_buffer_unlock(smooth_buf);
  }
  fx_renderer_set_corner_shape(fixture->renderer, FX_CORNER_SHAPE_CIRCULAR);
  struct wlr_buffer* circular_buf = render_transformed(fixture, output, 1, WL_OUTPUT_TRANSFORM_NORMAL);
  fx_renderer_set_corner_shape(fixture->renderer, FX_CORNER_SHAPE_SMOOTH);
  ok &= check(circular_buf != NULL, "circular corner frame renders");
  if (circular_buf != NULL) {
    ok &= fixture_read_pixel(fixture, circular_buf, 1, 1, circular[0])
        && fixture_read_pixel(fixture, circular_buf, 0, 2, circular[1])
        && fixture_read_pixel(fixture, circular_buf, 0, 3, circular[2]);
    wlr_buffer_unlock(circular_buf);
  }
  ok &= check(smooth[0][2] > 250 && circular[0][2] > 250, "both shapes cover the diagonal pixel alike");
  ok &= check(smooth[1][2] + 15 < circular[1][2], "the smooth curve leaves the edge earlier than the circle");
  ok &= check(smooth[2][2] < 250 && circular[2][2] > 250, "only the smooth curve still bends three pixels in");

  // r = half the side asks for a circle: (1, 1) lies outside it but inside a superellipse.
  wlr_scene_rect_set_corner_radius(rect, TEST_WIDTH / 2);
  struct wlr_buffer* circle_buf = render_transformed(fixture, output, 1, WL_OUTPUT_TRANSFORM_NORMAL);
  ok &= check(circle_buf != NULL, "circle frame renders");
  if (circle_buf != NULL) {
    uint8_t diagonal[4], center[4];
    ok &= fixture_read_pixel(fixture, circle_buf, 1, 1, diagonal)
        && fixture_read_pixel(fixture, circle_buf, TEST_WIDTH / 2, TEST_HEIGHT / 2, center)
        && check(diagonal[0] > 180 && diagonal[2] < 75, "full radius stays a circle")
        && check(center[2] > 250 && center[0] < 5, "circle center is covered");
    wlr_buffer_unlock(circle_buf);
  }

  // Oversized radius (r > half_min) must clamp to half_min so the circular arc never exits the box.
  wlr_scene_rect_set_size(rect, TEST_WIDTH, 8);
  wlr_scene_rect_set_corner_radius(rect, 12);
  struct wlr_buffer* clamped_pill_buf = render_transformed(fixture, output, 1, WL_OUTPUT_TRANSFORM_NORMAL);
  ok &= check(clamped_pill_buf != NULL, "clamped pill frame renders");
  if (clamped_pill_buf != NULL) {
    uint8_t top_edge[4];
    // At x = 6 (past half_min = 4, before unclamped r = 12), the top edge (y = 0) must be covered.
    ok &= fixture_read_pixel(fixture, clamped_pill_buf, 6, 0, top_edge)
        && check(top_edge[2] > 250 && top_edge[0] < 5, "oversized radius clamps to half_min on straight edge");
    wlr_buffer_unlock(clamped_pill_buf);
  }

  // Smooth G2 border must not be clipped between r and FX_SMOOTH_CORNER_EXTENT * r by CPU hole subtraction.
  wlr_scene_node_set_enabled(&rect->node, false);
  struct wlr_scene_border* border = wlr_scene_border_create(&scene->tree, red, red);
  const struct fx_corner_radii inner_r = corner_radii_all(4);
  const struct fx_corner_radii outer_r = corner_radii_all(5);
  wlr_scene_border_set_geometry(
      border, TEST_WIDTH, TEST_HEIGHT, 0, 1,
      (struct clipped_region){.area = {1, 1, TEST_WIDTH - 2, TEST_HEIGHT - 2}, .corners = inner_r}, inner_r, outer_r
  );
  struct wlr_buffer* border_buf = render_transformed(fixture, output, 4, WL_OUTPUT_TRANSFORM_NORMAL);
  ok &= check(border_buf != NULL, "smooth border frame renders");
  if (border_buf != NULL) {
    uint8_t arc_px[4];
    // At 4x scale, clipped_region.area starts at (4, 4) with r = 16; x = 21 is past r but inside the G2 curve.
    ok &= fixture_read_pixel(fixture, border_buf, 21, 4, arc_px)
        && check(arc_px[2] > 15, "smooth border curve past r is not CPU-clipped");
    wlr_buffer_unlock(border_buf);
  }

  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

static struct wlr_buffer* render_rounded_texture(
    struct fixture* fixture, struct wlr_texture* texture, struct fx_corner_fradii corners, struct clipped_fregion clip
) {
  struct wlr_buffer* target = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_render_pass* pass =
      target != NULL ? wlr_renderer_begin_buffer_pass(fixture->renderer, target, NULL) : NULL;
  if (!check(pass != NULL, "rounded texture pass")) {
    wlr_buffer_drop(target);
    return NULL;
  }
  const struct wlr_box box = {.width = TEST_WIDTH, .height = TEST_HEIGHT};
  wlr_render_pass_add_rect(
      pass, &(struct wlr_render_rect_options){.box = box, .color = {.a = 1}, .blend_mode = WLR_RENDER_BLEND_MODE_NONE}
  );
  if (texture != NULL) {
    fx_render_pass_add_texture(
        fx_get_render_pass(pass),
        &(struct fx_render_texture_options){
            .base = {.texture = texture, .dst_box = box}, .corners = corners, .clipped_region = clip
        }
    );
  } else {
    fx_render_pass_add_rounded_rect(
        fx_get_render_pass(pass),
        &(struct fx_render_rounded_rect_options){
            .base = {.box = box, .color = {.r = 1, .a = 1}}, .corners = corners, .clipped_region = clip
        }
    );
  }
  if (!check(wlr_render_pass_submit(pass), "rounded texture submits")) {
    wlr_buffer_drop(target);
    return NULL;
  }
  return target;
}

// A rounded texture matches a rounded rect of the same shape, and runs the rounding shader at its corners alone.
static bool test_rounded_texture(struct fixture* fixture) {
  struct wlr_buffer* source = create_output_buffer(fixture, DRM_FORMAT_ARGB8888, TEST_WIDTH, TEST_HEIGHT);
  struct wlr_render_pass* paint =
      source != NULL ? wlr_renderer_begin_buffer_pass(fixture->renderer, source, NULL) : NULL;
  if (!check(paint != NULL, "rounded texture source")) {
    wlr_buffer_drop(source);
    return false;
  }
  wlr_render_pass_add_rect(
      paint,
      &(struct wlr_render_rect_options){.box = {.width = TEST_WIDTH, .height = TEST_HEIGHT}, .color = {.r = 1, .a = 1}}
  );
  bool ok = check(wlr_render_pass_submit(paint), "rounded texture source renders");
  struct wlr_texture* texture = wlr_texture_from_buffer(fixture->renderer, source);
  ok &= check(texture != NULL, "rounded texture imports");

  // Radii of 2 and 1 bend over 4 and 2 pixels.
  const struct fx_corner_fradii outer = {2, 2, 2, 2}, inner = {1, 1, 1, 1};
  const struct wlr_box area = {4, 4, 8, 8};
  const struct {
    struct fx_corner_fradii corners;
    struct clipped_fregion clip;
    int plain_pixels;
  } cases[] = {
      {outer, {0}, 16 * 16 - 4 * 4 * 4},
      {{.top_left = 2}, {0}, 16 * 16 - 4 * 4},
      {{0}, {.area = area, .corners = inner}, 16 * 16 - 8 * 8},
      {{0}, {.area = area, .corners = inner, .inside = true}, 8 * 8 - 4 * 2 * 2},
      {outer, {.area = area, .corners = inner}, 16 * 16 - 8 * 8 - 4 * 4 * 4},
  };
  const size_t case_count = sizeof(cases) / sizeof(cases[0]);
  struct tex_shader* rounding = &fx_get_renderer(fixture->renderer)->shaders.tex_effects_rgba;
  const GLint alpha = rounding->alpha;
  // Its alpha uniform still holds the initial 0, so the rounding shader draws nothing until it is set.
  rounding->alpha = -1;
  for (size_t i = 0; ok && i < case_count; ++i) {
    struct wlr_buffer* frame = render_rounded_texture(fixture, texture, cases[i].corners, cases[i].clip);
    int plain_pixels = 0;
    for (int y = 0; frame != NULL && y < TEST_HEIGHT; ++y) {
      for (int x = 0; x < TEST_WIDTH; ++x) {
        uint8_t pixel[4];
        ok &= fixture_read_pixel(fixture, frame, x, y, pixel);
        plain_pixels += pixel[2] == 255;
      }
    }
    ok &= check(plain_pixels == cases[i].plain_pixels, "only the corners run the rounding shader");
    wlr_buffer_drop(frame);
  }
  rounding->alpha = alpha;
  for (size_t i = 0; ok && i < case_count; ++i) {
    struct wlr_buffer* frame = render_rounded_texture(fixture, texture, cases[i].corners, cases[i].clip);
    struct wlr_buffer* expected = render_rounded_texture(fixture, NULL, cases[i].corners, cases[i].clip);
    ok &= frame != NULL && expected != NULL;
    for (int y = 0; ok && y < TEST_HEIGHT; ++y) {
      for (int x = 0; x < TEST_WIDTH; ++x) {
        uint8_t pixel[4], want[4];
        ok &= fixture_read_pixel(fixture, frame, x, y, pixel) && fixture_read_pixel(fixture, expected, x, y, want);
        ok &= check(abs(pixel[2] - want[2]) <= 1, "a rounded texture matches a rounded rect");
      }
    }
    wlr_buffer_drop(frame);
    wlr_buffer_drop(expected);
  }
  wlr_texture_destroy(texture);
  wlr_buffer_drop(source);
  return ok;
}

static bool test_audio_inputs(struct fixture* fixture) {
  struct wlr_output* second = wlr_headless_add_output(fixture->backend, TEST_WIDTH, TEST_HEIGHT);
  if (!check(second != NULL, "second audio output")) {
    return false;
  }
  if (!check(wlr_output_init_render(second, fixture->allocator, fixture->renderer), "second audio renderer")) {
    wlr_output_destroy(second);
    return false;
  }
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* outputs[2] = {
      wlr_scene_output_create(scene, fixture->output),
      wlr_scene_output_create(scene, second),
  };
  const float white[4] = {1, 1, 1, 1};
  struct wlr_scene_rect* live = wlr_scene_rect_create(&scene->tree, 8, 16, white);
  struct wlr_scene_rect* copy = wlr_scene_rect_create(&scene->tree, 8, 16, white);
  wlr_scene_node_set_position(&copy->node, 8, 0);
  struct fx_effect_shader* shader = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_WINDOW,
      "vec4 window(vec2 uv) { return vec4(umbriel_audio_spectrum(0.0), umbriel_audio_available(), 0.0, 1.0); }", "audio"
  );
  bool ok = check(shader != NULL, "audio helpers compile");
  wlr_scene_node_set_animation(&live->node, FX_SLOT_WINDOW, shader, NULL);
  const float levels[2][FX_AUDIO_VALUES] = {{0.25f, [FX_AUDIO_BANDS] = 1}, {0.75f, [FX_AUDIO_BANDS] = 1}};
  for (unsigned i = 0; i < 2; ++i) {
    wlr_scene_output_set_effect_audio(outputs[i], levels[i]);
  }
  // The same scene node draws with each output's latched input, including after the other output drew.
  for (unsigned i = 0; i < 3; ++i) {
    unsigned index = i % 2;
    struct wlr_buffer* buffer = render_transformed(fixture, outputs[index], 1, WL_OUTPUT_TRANSFORM_NORMAL);
    ok &= check(buffer != NULL, "audio output draws");
    if (buffer != NULL) {
      uint8_t pixel[4];
      ok &= fixture_read_pixel(fixture, buffer, 4, 4, pixel)
          && check(
                abs(pixel[2] - (index == 0 ? 64 : 191)) < 3 && pixel[1] > 250, "shared node uses this output's audio"
          );
      wlr_buffer_unlock(buffer);
    }
  }
  wlr_scene_node_copy_animations_for_snapshot(&copy->node, &live->node);
  const float changed[FX_AUDIO_VALUES] = {1, [FX_AUDIO_BANDS] = 1};
  wlr_scene_output_set_effect_audio(outputs[0], changed);
  struct wlr_buffer* buffer = render_transformed(fixture, outputs[0], 1, WL_OUTPUT_TRANSFORM_NORMAL);
  ok &= check(buffer != NULL, "audio snapshot draws");
  if (buffer != NULL) {
    uint8_t pixel[4];
    ok &= fixture_read_pixel(fixture, buffer, 4, 4, pixel)
        && check(pixel[2] > 250 && pixel[1] > 250, "live input changes");
    ok &= fixture_read_pixel(fixture, buffer, 12, 4, pixel)
        && check(pixel[2] > 250 && pixel[1] > 250, "closing copy uses the output audio");
    wlr_buffer_unlock(buffer);
  }
  wlr_scene_output_set_effect_audio(outputs[0], (float[FX_AUDIO_VALUES]){0});
  buffer = render_transformed(fixture, outputs[0], 1, WL_OUTPUT_TRANSFORM_NORMAL);
  ok &= check(buffer != NULL, "unavailable audio draws");
  if (buffer != NULL) {
    uint8_t pixel[4];
    ok &= fixture_read_pixel(fixture, buffer, 4, 4, pixel)
        && check(pixel[2] < 3 && pixel[1] < 3, "GPU input clears after availability loss");
    ok &= fixture_read_pixel(fixture, buffer, 12, 4, pixel)
        && check(pixel[2] < 3 && pixel[1] < 3, "closing copy clears after availability loss");
    wlr_buffer_unlock(buffer);
  }
  struct wlr_output_state power;
  wlr_output_state_init(&power);
  wlr_output_state_set_enabled(&power, true);
  ok &= check(wlr_output_commit_state(second, &power), "second output enables");
  // Only a visible reader on an enabled output asks for audio frames.
  ok &= check(wlr_scene_output_audio_active(outputs[1]), "a visible reader requests audio frames");
  wlr_scene_node_set_enabled(&live->node, false);
  ok &= check(wlr_scene_output_audio_active(outputs[1]), "a visible closing copy requests audio frames");
  wlr_scene_node_set_enabled(&copy->node, false);
  ok &= check(!wlr_scene_output_audio_active(outputs[1]), "hidden readers do not request audio frames");
  wlr_scene_node_set_enabled(&live->node, true);
  wlr_scene_node_set_position(&live->node, 10 * TEST_WIDTH, 0);
  ok &= check(!wlr_scene_output_audio_active(outputs[1]), "a reader outside the output does not");
  struct fx_effect_shader* reader = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_CURSOR,
      "vec4 cursor(vec2 uv) { return vec4(umbriel_audio_spectrum(0.0), 0.0, 0.0, 1.0); }", "audio-cursor"
  );
  wlr_scene_output_set_cursor_effect(outputs[1], reader, NULL, 2);
  wlr_scene_output_set_effect_pointer(outputs[1], 12, 12, false);
  ok &= check(!wlr_scene_output_audio_active(outputs[1]), "a hidden pointer does not");
  wlr_scene_output_set_effect_pointer(outputs[1], 12, 12, true);
  ok &= check(wlr_scene_output_audio_active(outputs[1]), "a shown pointer does");
  wlr_scene_output_set_cursor_effect(outputs[1], NULL, NULL, 0);
  wlr_scene_node_set_position(&live->node, 0, 0);
  wlr_output_state_set_enabled(&power, false);
  ok &= check(wlr_output_commit_state(second, &power), "second output disables");
  wlr_output_state_finish(&power);
  ok &= check(!wlr_scene_output_audio_active(outputs[1]), "a disabled output does not");
  fx_effect_shader_unref(reader);
  fx_effect_shader_unref(shader);
  wlr_scene_node_destroy(&scene->tree.node);
  wlr_output_destroy(second);
  return ok;
}

// A screen program shades the whole output after the scene and a cursor program
// the square around the pointer after it. A hidden pointer drops the cursor
// effect, captures exclude both, motion damages only the two squares, and a
// re-set cursor effect waits for a pointer push. The square and the pointer uv
// follow scale and rotation.
static bool test_output_effects(struct fixture* fixture) {
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* scene_output = wlr_scene_output_create(scene, fixture->output);
  const float blue[4] = {0, 0, 1, 1};
  wlr_scene_rect_create(&scene->tree, TEST_WIDTH, TEST_HEIGHT, blue);
  struct fx_effect_shader* screen = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_SCREEN, "vec4 screen(vec2 uv) { return umbriel_sample(uv).bgra; }", "screen"
  );
  struct fx_effect_shader* cursor = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_CURSOR,
      "vec4 cursor(vec2 uv) { if (distance(uv, umbriel_pointer) >= 0.5) return umbriel_sample(uv);"
      " return umbriel_sample(uv).r > 0.5 ? vec4(0.0, 1.0, 0.0, 1.0) : vec4(0.0, 0.0, 0.0, 1.0); }",
      "cursor"
  );
  // Paints only the texels within 0.15 uv of the pointer.
  struct fx_effect_shader* marker = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_CURSOR,
      "vec4 cursor(vec2 uv) { return distance(uv, umbriel_pointer) < 0.15 ? vec4(0.0, 1.0, 0.0, 1.0) : "
      "umbriel_sample(uv); }",
      "cursor-marker"
  );
  bool ok = check(screen != NULL && cursor != NULL && marker != NULL, "screen and cursor programs compile");
  struct fx_animation_parameters parameters = {.progress = 1, .linear_progress = 1, .direction = 1};
  wlr_scene_output_set_screen_effect(scene_output, screen, &parameters);
  wlr_scene_output_set_cursor_effect(scene_output, cursor, &parameters, 2);
  wlr_scene_output_set_effect_pointer(scene_output, 12, 12, true);
  struct wlr_output_state state;
  struct wlr_buffer* rendered = fixture_render_scene(fixture, scene_output, &state);
  ok &= check(rendered != NULL, "renders");
  if (rendered != NULL) {
    uint8_t far[4], at_pointer[4];
    ok &= fixture_read_pixel(fixture, rendered, 2, 2, far)
        && check(far[2] > 250 && far[0] < 5, "the screen effect swapped the whole output to red");
    ok &= fixture_read_pixel(fixture, rendered, 12, 12, at_pointer)
        && check(at_pointer[1] > 250, "the cursor effect reads the screen effect's result");
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  // A hidden pointer removes the cursor square.
  wlr_scene_output_set_effect_pointer(scene_output, 12, 12, false);
  rendered = fixture_render_scene(fixture, scene_output, &state);
  if (rendered != NULL) {
    uint8_t at_pointer[4];
    ok &= fixture_read_pixel(fixture, rendered, 12, 12, at_pointer)
        && check(at_pointer[1] < 5 && at_pointer[2] > 250, "a hidden pointer has no cursor effect");
    wlr_buffer_unlock(rendered);
  }
  wlr_output_state_finish(&state);
  // With in_capture off, a capture reads the output without the output effects.
  const struct wlr_drm_format* format = get_render_format(fixture, DRM_FORMAT_ARGB8888);
  struct wlr_swapchain* swapchain = wlr_swapchain_create(fixture->allocator, TEST_WIDTH, TEST_HEIGHT, format);
  struct wlr_scene_output_state_options options = {.swapchain = swapchain, .effect_capture_pending = true};
  wlr_scene_output_set_effect_pointer(scene_output, 12, 12, true);
  wlr_output_state_init(&state);
  ok &= check(
      wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL,
      "renders with a pending capture"
  );
  if (ok) {
    uint8_t display[4], captured[4];
    ok &= fixture_read_display_pixel(fixture, state.buffer, 2, 2, display)
        && check(display[2] > 250 && display[0] < 5, "the display keeps the screen effect");
    ok &= fixture_read_display_pixel(fixture, state.buffer, 12, 12, display)
        && check(display[1] > 250, "the display keeps the cursor effect");
    ok &= fixture_read_pixel(fixture, state.buffer, 2, 2, captured)
        && check(captured[0] > 250 && captured[2] < 5, "the capture has no screen effect");
    ok &= fixture_read_pixel(fixture, state.buffer, 12, 12, captured)
        && check(captured[0] > 250 && captured[1] < 5, "the capture has no cursor effect");
  }
  wlr_output_state_finish(&state);
  // Without a screen effect, motion damages only the old and new cursor squares.
  wlr_scene_output_set_screen_effect(scene_output, NULL, NULL);
  options.effect_capture_pending = false;
  wlr_output_state_init(&state);
  ok &= check(wlr_scene_output_build_state(scene_output, &state, &options), "renders the cursor effect alone");
  scene_output_acknowledge_damage(scene_output, &state);
  wlr_output_state_finish(&state);
  wlr_scene_output_set_effect_pointer(scene_output, 4, 4, true);
  wlr_output_state_init(&state);
  ok &= check(wlr_scene_output_build_state(scene_output, &state, &options), "renders after motion");
  ok &= check(
      pixman_region32_contains_point(&state.damage, 2, 2, NULL)
          && pixman_region32_contains_point(&state.damage, 6, 6, NULL),
      "motion damages the new square"
  );
  ok &= check(
      pixman_region32_contains_point(&state.damage, 10, 10, NULL)
          && pixman_region32_contains_point(&state.damage, 14, 14, NULL),
      "motion damages the old square"
  );
  ok &= check(
      !pixman_region32_contains_point(&state.damage, 8, 8, NULL)
          && !pixman_region32_contains_point(&state.damage, 0, 15, NULL),
      "motion damages nothing else"
  );
  scene_output_acknowledge_damage(scene_output, &state);
  wlr_output_state_finish(&state);
  // Pointer updates while the cursor effect is cleared are dropped: a re-set effect draws nothing until the
  // pointer is pushed again. A one-pixel change inside the old square then damages only itself.
  struct wlr_scene_rect* dot = wlr_scene_rect_create(&scene->tree, 1, 1, blue);
  wlr_scene_node_set_position(&dot->node, 3, 3);
  wlr_scene_output_set_cursor_effect(scene_output, NULL, NULL, 0);
  wlr_scene_output_set_effect_pointer(scene_output, 12, 12, false);
  wlr_scene_output_set_cursor_effect(scene_output, cursor, &parameters, 2);
  wlr_output_state_init(&state);
  ok &= check(
      wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL,
      "renders the re-set cursor effect"
  );
  if (state.buffer != NULL) {
    uint8_t old_square[4];
    ok &= fixture_read_display_pixel(fixture, state.buffer, 4, 4, old_square)
        && check(old_square[0] > 250, "a re-set cursor effect draws nothing at the stale pointer");
  }
  scene_output_acknowledge_damage(scene_output, &state);
  wlr_output_state_finish(&state);
  const float near_blue[4] = {0, 0, 0.5, 1};
  wlr_scene_rect_set_color(dot, near_blue);
  wlr_output_state_init(&state);
  ok &= check(wlr_scene_output_build_state(scene_output, &state, &options), "renders the changed pixel");
  ok &= check(
      pixman_region32_contains_point(&state.damage, 3, 3, NULL)
          && !pixman_region32_contains_point(&state.damage, 2, 2, NULL)
          && !pixman_region32_contains_point(&state.damage, 6, 6, NULL),
      "an inactive cursor effect grows no damage around the stale pointer"
  );
  wlr_output_state_finish(&state);
  wlr_scene_output_set_effect_pointer(scene_output, 12, 12, true);
  wlr_output_state_init(&state);
  ok &= check(
      wlr_scene_output_build_state(scene_output, &state, &options) && state.buffer != NULL,
      "renders after the pointer push"
  );
  if (state.buffer != NULL) {
    uint8_t at_pointer[4];
    ok &= fixture_read_display_pixel(fixture, state.buffer, 12, 12, at_pointer)
        && check(at_pointer[0] < 5 && at_pointer[1] < 5, "the pushed pointer draws the cursor effect");
  }
  wlr_output_state_finish(&state);
  wlr_swapchain_destroy(swapchain);
  wlr_scene_node_destroy(&dot->node);
  // At scale 2, normal and rotated, the square sits around the pointer's logical position and the pointer uv
  // marks it inside the square: the transposed point stays unpainted.
  wlr_scene_output_set_cursor_effect(scene_output, marker, &parameters, 2);
  wlr_scene_output_set_effect_pointer(scene_output, 6.9, 2.1, true);
  for (int rotated = 0; rotated < 2; rotated++) {
    const enum wl_output_transform transform = rotated ? WL_OUTPUT_TRANSFORM_90 : WL_OUTPUT_TRANSFORM_NORMAL;
    rendered = render_transformed(fixture, scene_output, 2, transform);
    ok &= check(rendered != NULL, rotated ? "rotated scale-2 frame" : "scale-2 frame");
    if (rendered != NULL) {
      uint8_t pixel[4];
      ok &= read_logical(fixture, rendered, transform, 6.9f, 2.1f, pixel)
          && is_colour(pixel, 0, 255, 0, "the pointer's texel is painted");
      ok &= read_logical(fixture, rendered, transform, 6.1f, 2.9f, pixel)
          && is_colour(pixel, 0, 0, 255, "the transposed texel is not");
      ok &= read_logical(fixture, rendered, transform, 2.1f, 6.9f, pixel)
          && is_colour(pixel, 0, 0, 255, "outside the square is untouched");
      wlr_buffer_unlock(rendered);
    }
  }
  // Motion samples use the same logical coordinate system under scale/rotation.
  struct fx_effect_shader* trail = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_CURSOR,
      "vec4 cursor(vec2 uv) { for (int i = 0; i < 8; ++i) {"
      " if (i < umbriel_pointer_count && length((uv - umbriel_pointer_history[i].xy) * umbriel_size) < 0.6)"
      " return vec4(0.0, 1.0 - umbriel_pointer_history[i].z, 0.0, 1.0); } return umbriel_sample(uv); }",
      "trail-probe"
  );
  ok &= check(trail != NULL, "motion history shader compiles");
  wlr_scene_output_set_cursor_effect(scene_output, trail, NULL, 1);
  wlr_scene_output_set_effect_time(scene_output, 1000);
  wlr_scene_output_set_effect_pointer(scene_output, 1.25, 2.25, true);
  wlr_scene_output_set_effect_time(scene_output, 1100);
  wlr_scene_output_set_effect_pointer(scene_output, 6.25, 2.25, true);
  ok &= check(wlr_scene_output_cursor_motion_active(scene_output), "motion requests fade frames");
  for (int rotated = 0; rotated < 2; ++rotated) {
    const enum wl_output_transform transform = rotated ? WL_OUTPUT_TRANSFORM_90 : WL_OUTPUT_TRANSFORM_NORMAL;
    rendered = render_transformed(fixture, scene_output, 2, transform);
    ok &= check(rendered != NULL, "motion frame renders");
    if (rendered != NULL) {
      uint8_t pixel[4];
      ok &= read_logical(fixture, rendered, transform, 1.25f, 2.25f, pixel)
          && check(
                pixel[1] > 220 && pixel[1] < 240 && pixel[0] < 5, "old position outside current radius receives its age"
          );
      ok &= read_logical(fixture, rendered, transform, 6.25f, 2.25f, pixel)
          && is_colour(pixel, 0, 255, 0, "newest sample remains bright");
      wlr_buffer_unlock(rendered);
    }
  }
  wlr_scene_output_set_effect_time(scene_output, 1400);
  ok &= check(!wlr_scene_output_cursor_motion_active(scene_output), "expired history stops requesting frames");
  rendered = render_transformed(fixture, scene_output, 2, WL_OUTPUT_TRANSFORM_NORMAL);
  if (rendered != NULL) {
    uint8_t pixel[4];
    ok &= read_logical(fixture, rendered, WL_OUTPUT_TRANSFORM_NORMAL, 1.25f, 2.25f, pixel)
        && is_colour(pixel, 0, 0, 255, "expired tail restores backdrop");
    wlr_buffer_unlock(rendered);
  } else {
    ok &= check(false, "cleanup frame renders");
  }
  wlr_scene_output_set_effect_pointer(scene_output, 3, 3, true);
  wlr_scene_output_set_effect_pointer(scene_output, 3, 3, false);
  ok &= check(!wlr_scene_output_cursor_motion_active(scene_output), "hide clears history");
  wlr_scene_output_set_effect_pointer(scene_output, 3, 3, true);
  wlr_scene_output_set_effect_pointer(scene_output, -1, 3, true);
  ok &= check(!wlr_scene_output_cursor_motion_active(scene_output), "leaving output clears history");
  wlr_scene_output_set_effect_pointer(scene_output, 3, 3, true);
  wlr_scene_output_set_cursor_effect(scene_output, marker, NULL, 1);
  ok &= check(!wlr_scene_output_cursor_motion_active(scene_output), "program change clears history");
  fx_effect_shader_unref(trail);
  struct fx_effect_shader* long_tail = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_CURSOR,
      "vec4 cursor(vec2 uv) { for (int i=0;i<64;++i) { if (i<umbriel_pointer_count &&"
      " length((uv-umbriel_pointer_path[i].xy)*umbriel_size)<0.6) return vec4(0.0,1.0,0.0,1.0); }"
      " return umbriel_sample(uv); }",
      "long-tail"
  );
  ok &= check(long_tail != NULL, "long path compiles");
  wlr_scene_output_set_cursor_effect(scene_output, long_tail, NULL, 1);
  for (unsigned i = 0; i < 40; ++i) {
    wlr_scene_output_set_effect_time(scene_output, 2000 + i * 32);
    wlr_scene_output_set_effect_pointer(scene_output, i == 0 ? 1.25 : 5.25 + (i % 2), 2.25, true);
  }
  ok &= check(wlr_scene_output_cursor_motion_active(scene_output), "long tail survives beyond 300 ms");
  rendered = render_transformed(fixture, scene_output, 2, WL_OUTPUT_TRANSFORM_NORMAL);
  ok &= check(rendered != NULL, "long path renders");
  if (rendered != NULL) {
    uint8_t pixel[4];
    ok &= read_logical(fixture, rendered, WL_OUTPUT_TRANSFORM_NORMAL, 1.25f, 2.25f, pixel)
        && is_colour(pixel, 0, 255, 0, "old path survives forty motion samples");
    wlr_buffer_unlock(rendered);
  }
  wlr_scene_output_set_effect_time(scene_output, 5248);
  ok &= check(!wlr_scene_output_cursor_motion_active(scene_output), "long path expires after two seconds");
  wlr_scene_output_set_cursor_effect(scene_output, NULL, NULL, 0);
  fx_effect_shader_unref(long_tail);
  // NULL parameters are zeroed, also when the same program is set again.
  wlr_scene_output_set_screen_effect(scene_output, screen, NULL);
  wlr_scene_output_set_screen_effect(scene_output, screen, NULL);
  wlr_scene_output_set_cursor_effect(scene_output, marker, NULL, 2);
  wlr_scene_output_set_screen_effect(scene_output, NULL, NULL);
  wlr_scene_output_set_cursor_effect(scene_output, NULL, NULL, 0);
  fx_effect_shader_unref(screen);
  fx_effect_shader_unref(cursor);
  fx_effect_shader_unref(marker);
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

#include "workspace_reveal.h"

static bool test_capture_scheduling(struct fixture* fixture) {
  const float white[4] = {1, 1, 1, 1};
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_rect* rect = wlr_scene_rect_create(&scene->tree, 16, 16, white);
  struct wlr_ext_image_capture_source_v1* source = wlr_ext_image_capture_source_v1_create_with_scene_node(
      &scene->tree.node, wl_display_get_event_loop(fixture->display), fixture->allocator, fixture->renderer
  );
  if (!check(source != NULL, "capture source created")) {
    wlr_scene_node_destroy(&scene->tree.node);
    return false;
  }
  struct wlr_scene_output* capture = wl_container_of(scene->outputs.next, capture, link);
  struct wlr_output* output = capture->output;
  source->impl->start(source, false);
  bool ok = check(output->width == 16 && output->height == 16, "capture starts at scene size");
  ok &= check(!umbrielfx_scene_capture_source_destroy_if_unused(source), "an active session keeps its source");

  pixman_region32_clear(&capture->pending_commit_damage);
  output->needs_frame = false;
  uint32_t commits = output->commit_seq;
  for (int i = 0; i < 10; i++) {
    umbrielfx_scene_capture_source_refresh(source);
  }
  ok &= check(output->commit_seq == commits, "unchanged bounds do not render");
  commits = output->commit_seq;
  for (int i = 0; i < 10; i++) {
    wl_signal_emit_mutable(&output->events.frame, output);
  }
  ok &= check(output->commit_seq == commits, "idle frame events do not render");

  commits = output->commit_seq;
  source->impl->request_frame(source, true);
  wl_signal_emit_mutable(&output->events.frame, output);
  ok &= check(output->commit_seq == commits + 1, "a session with accumulated damage gets a frame");
  commits = output->commit_seq;
  pixman_region32_clear(&capture->pending_commit_damage);
  output->needs_frame = false;
  wl_signal_emit_mutable(&output->events.frame, output);
  ok &= check(output->commit_seq == commits, "the requested frame is not repeated");

  const float red[4] = {1, 0, 0, 1};
  wlr_scene_rect_set_color(rect, red);
  wl_signal_emit_mutable(&output->events.frame, output);
  ok &= check(output->commit_seq == commits + 1, "scene damage renders a new frame");
  commits = output->commit_seq;

  wlr_scene_rect_set_size(rect, 12, 8);
  umbrielfx_scene_capture_source_refresh(source);
  ok &= check(output->width == 12 && output->height == 8, "changed bounds refresh capture constraints");
  ok &= check(output->commit_seq == commits + 1, "changed bounds render once");
  source->impl->stop(source);
  ok &= check(umbrielfx_scene_capture_source_destroy_if_unused(source), "an unreferenced idle source is released");
  wlr_scene_node_destroy(&scene->tree.node);
  return ok;
}

#define LIVE_BLUR_WIDTH 64
#define LIVE_BLUR_HEIGHT 48

// One of the two scenes test_live_blur_cache steps in lockstep: a backdrop of rects and a window buffer, and a
// layer holding a live blur with a translucent surface above it, like a notification.
struct live_blur_scene {
  struct wlr_output* output;
  struct wlr_swapchain* swapchain;
  struct wlr_scene* scene;
  struct wlr_scene_output* scene_output;
  struct wlr_scene_rect* near;
  struct wlr_scene_rect* far;
  struct wlr_scene_rect* cover;
  // Large enough to hide the first blur; outside the output until a step moves it in.
  struct wlr_scene_rect* cover_all;
  struct wlr_scene_buffer* window;
  struct wlr_scene_tree* layer;
  struct wlr_scene_blur* blur;
  struct wlr_scene_buffer* surface;
  // A second live blur above the first, overlapping its right edge, and a rect beneath only its own reach.
  struct wlr_scene_blur* upper;
  struct wlr_scene_buffer* upper_surface;
  struct wlr_scene_rect* beneath_upper;
  // A bordered frame beneath the blurs whose static border effect draws into their reach.
  struct wlr_scene_tree* bordered;
  struct fx_animation_parameters border_parameters;
  // Content out of the blurs' reach whose cast shadow falls beneath them.
  struct wlr_scene_rect* caster;
  // Which surface commits each frame.
  bool commit_upper;
  int width, height;
};

// An output mode, scale and transform under which the scene's logical layout covers about 64x48.
struct live_blur_output {
  const char* name;
  int width, height;
  float scale;
  enum wl_output_transform transform;
};

// How many live blur draws on the output composited a kept level.
static size_t live_blur_reuses(const struct wlr_scene_output* scene_output) {
  return scene_output->live_blur_cache != NULL ? scene_output->live_blur_cache->reuses : 0;
}

static bool live_blur_output_init(
    struct fixture* fixture, struct live_blur_scene* s, const struct live_blur_output* geometry, bool cache
) {
  *s = (struct live_blur_scene){.width = geometry->width, .height = geometry->height};
  s->output = wlr_headless_add_output(fixture->backend, geometry->width, geometry->height);
  const struct wlr_drm_format* format = get_render_format(fixture, DRM_FORMAT_ARGB8888);
  if (s->output == NULL
      || format == NULL
      || !wlr_output_init_render(s->output, fixture->allocator, fixture->renderer)) {
    return false;
  }
  struct wlr_output_state output_state;
  wlr_output_state_init(&output_state);
  wlr_output_state_set_enabled(&output_state, true);
  wlr_output_state_set_custom_mode(&output_state, geometry->width, geometry->height, 0);
  wlr_output_state_set_scale(&output_state, geometry->scale);
  wlr_output_state_set_transform(&output_state, geometry->transform);
  const bool committed = wlr_output_commit_state(s->output, &output_state);
  wlr_output_state_finish(&output_state);
  if (!committed) {
    return false;
  }
  s->swapchain = wlr_swapchain_create(fixture->allocator, geometry->width, geometry->height, format);
  s->scene = wlr_scene_create();
  if (s->swapchain == NULL || s->scene == NULL) {
    return false;
  }
  s->scene->live_blur_cache_disabled = !cache;
  s->scene_output = wlr_scene_output_create(s->scene, s->output);
  wlr_scene_output_set_direct_scanout_enabled(s->scene_output, false);
  return true;
}

static bool live_blur_scene_init(
    struct fixture* fixture, struct live_blur_scene* s, const struct live_blur_output* geometry, bool cache, bool upper,
    struct fx_effect_shader* border_effect
) {
  if (!live_blur_output_init(fixture, s, geometry, cache)) {
    return false;
  }
  // No noise: it hashes the interpolated texture coordinate, which moves in its last bits with the shape of
  // the redrawn rectangles, so two correct frames with different damage differ by up to the noise amount.
  wlr_scene_set_blur_data(s->scene, 2, 2, 0.0f, 0.9f, 1.1f, 1.2f);
  const float white[4] = {1, 1, 1, 1};
  const float blue[4] = {0, 0, 1, 1};
  // Translucent, so raised above the blur it covers nothing.
  const float green[4] = {0, 0.56f, 0, 0.7f};
  const float red[4] = {0.9f, 0.1f, 0.1f, 1};
  wlr_scene_rect_create(&s->scene->tree, LIVE_BLUR_WIDTH, LIVE_BLUR_HEIGHT, white);
  struct wlr_scene_rect* stripe = wlr_scene_rect_create(&s->scene->tree, 7, LIVE_BLUR_HEIGHT, blue);
  wlr_scene_node_set_position(&stripe->node, 30, 0);
  // Within the blur's reach, and far outside it.
  s->near = wlr_scene_rect_create(&s->scene->tree, 6, 5, green);
  wlr_scene_node_set_position(&s->near->node, 16, 30);
  s->far = wlr_scene_rect_create(&s->scene->tree, 3, 3, red);
  wlr_scene_node_set_position(&s->far->node, 60, 2);
  const float window_color[4] = {0.5f, 0.2f, 0.1f, 1};
  struct wlr_buffer* window_buffer = create_mask_window_buffer(fixture, 12, 10, window_color, (struct wlr_box){0});
  if (window_buffer == NULL) {
    return false;
  }
  s->window = wlr_scene_buffer_create(&s->scene->tree, window_buffer);
  wlr_buffer_drop(window_buffer);
  wlr_scene_node_set_position(&s->window->node, 36, 8);

  // Beneath both blurs, within the reach of the upper one only until the lower one moves.
  const float cyan[4] = {0.1f, 0.6f, 0.6f, 1};
  s->beneath_upper = wlr_scene_rect_create(&s->scene->tree, 3, 3, cyan);
  wlr_scene_node_set_position(&s->beneath_upper->node, 60, 22);

  if (border_effect != NULL) {
    s->bordered = wlr_scene_tree_create(&s->scene->tree);
    wlr_scene_node_set_position(&s->bordered->node, 4, 12);
    struct wlr_scene_border* border = wlr_scene_border_create(s->bordered, white, white);
    wlr_scene_border_set_geometry(
        border, 10, 14, 1, 0, (struct clipped_region){.area = {1, 1, 8, 12}}, (struct fx_corner_radii){0},
        (struct fx_corner_radii){0}
    );
    s->border_parameters =
        (struct fx_animation_parameters){.progress = 1, .linear_progress = 1, .direction = 1, .scale = 1, .expand = 5};
    fx_parameters_add_uniform(&s->border_parameters, "glow", FX_UNIFORM_FLOAT, 1)->floats[0] = 0.8f;
    wlr_scene_node_set_animation(&s->bordered->node, FX_SLOT_BORDER_EFFECT, border_effect, &s->border_parameters);

    struct wlr_scene_shadow* shadow = wlr_scene_shadow_create(&s->scene->tree, 8, 34, 0, 1, blue);
    wlr_scene_node_set_position(&shadow->node, 32, 0);
    wlr_scene_shadow_set_clipped_region(shadow, (struct clipped_region){.area = {-32, 1, 4, 32}});
    struct wlr_scene_tree* window = wlr_scene_tree_create(&s->scene->tree);
    s->caster = wlr_scene_rect_create(window, 4, 32, white);
    struct wlr_scene_tree* frame = wlr_scene_tree_create(window);
    border = wlr_scene_border_create(frame, white, white);
    wlr_scene_border_set_geometry(
        border, 4, 32, 1, 0, (struct clipped_region){.area = {1, 1, 2, 30}}, (struct fx_corner_radii){0},
        (struct fx_corner_radii){0}
    );
    struct fx_animation_parameters parameters = s->border_parameters;
    parameters.expand = 0;
    wlr_scene_node_set_animation(&frame->node, FX_SLOT_BORDER_EFFECT, border_effect, &parameters);
    wlr_scene_shadow_set_animation_source(shadow, &window->node, blue);
  }

  s->layer = wlr_scene_tree_create(&s->scene->tree);
  wlr_scene_node_set_position(&s->layer->node, 22, 16);
  s->blur = wlr_scene_blur_create(s->layer, 20, 12);
  wlr_scene_blur_set_corner_radii(s->blur, (struct fx_corner_radii){3, 3, 3, 3});
  const float surface_color[4] = {0.1f, 0.1f, 0.2f, 0.5f};
  struct wlr_buffer* surface_buffer = create_mask_window_buffer(fixture, 20, 12, surface_color, (struct wlr_box){0});
  if (surface_buffer == NULL) {
    return false;
  }
  s->surface = wlr_scene_buffer_create(s->layer, surface_buffer);
  wlr_buffer_drop(surface_buffer);
  wlr_scene_blur_set_transparency_mask_source(s->blur, s->surface);
  wlr_scene_blur_set_ignore_alpha(s->blur, 0.3f);

  // Its kept texels next to the first blur hold that blur's composite in their backdrop.
  struct wlr_scene_tree* upper_layer = wlr_scene_tree_create(&s->scene->tree);
  wlr_scene_node_set_position(&upper_layer->node, 36, 20);
  s->upper = wlr_scene_blur_create(upper_layer, 24, 20);
  struct wlr_buffer* upper_buffer = create_mask_window_buffer(fixture, 24, 20, surface_color, (struct wlr_box){0});
  if (upper_buffer == NULL) {
    return false;
  }
  s->upper_surface = wlr_scene_buffer_create(upper_layer, upper_buffer);
  wlr_buffer_drop(upper_buffer);
  wlr_scene_node_set_enabled(&upper_layer->node, upper);

  // Above everything, kept out of the blur's reach until a step moves it over.
  const float black[4] = {0, 0, 0, 1};
  s->cover = wlr_scene_rect_create(&s->scene->tree, 4, 4, black);
  wlr_scene_node_set_position(&s->cover->node, 0, 44);
  s->cover_all = wlr_scene_rect_create(&s->scene->tree, 40, 26, black);
  wlr_scene_node_set_position(&s->cover_all->node, 0, -40);
  return true;
}

static void live_blur_scene_finish(struct live_blur_scene* s) {
  wlr_swapchain_destroy(s->swapchain);
  if (s->scene != NULL) {
    wlr_scene_node_destroy(&s->scene->tree.node);
  }
  if (s->output != NULL) {
    wlr_output_destroy(s->output);
  }
}

static bool live_blur_scene_render(
    struct fixture* fixture, struct live_blur_scene* s, struct wlr_color_transform* transform, uint8_t* pixels
) {
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  struct wlr_scene_output_state_options options = {.swapchain = s->swapchain, .color_transform = transform};
  bool ok = wlr_scene_output_build_state(s->scene_output, &state, &options) && state.buffer != NULL;
  if (ok) {
    scene_output_acknowledge_damage(s->scene_output, &state);
    ok = read_buffer(fixture, state.buffer, DRM_FORMAT_ARGB8888, s->width * 4, pixels);
  }
  wlr_output_state_finish(&state);
  return ok;
}

// A surface commits a new buffer and damages only the bar it changed, as a notification's countdown does.
static bool live_blur_surface_commit(struct fixture* fixture, struct live_blur_scene* s, int step) {
  struct wlr_scene_blur* blur = s->commit_upper ? s->upper : s->blur;
  struct wlr_scene_buffer* surface = s->commit_upper ? s->upper_surface : s->surface;
  const int width = blur->width;
  const int height = blur->height;
  const float surface_color[4] = {0.1f, 0.1f, 0.2f, 0.5f};
  const struct wlr_box bar = {.x = 2, .y = height - 3, .width = 2 + step % (width - 4), .height = 2};
  struct wlr_buffer* buffer = create_mask_window_buffer(fixture, width, height, surface_color, bar);
  if (buffer == NULL) {
    return false;
  }
  pixman_region32_t damage;
  pixman_region32_init_rect(&damage, 0, bar.y, width, bar.height);
  wlr_scene_buffer_set_buffer_with_damage(surface, buffer, &damage);
  pixman_region32_fini(&damage);
  wlr_buffer_drop(buffer);
  return true;
}

enum live_blur_step {
  LIVE_BLUR_SURFACE,
  LIVE_BLUR_FAR,
  LIVE_BLUR_NEAR,
  // Changes beneath on every frame of the step.
  LIVE_BLUR_NEAR_EVERY,
  LIVE_BLUR_WINDOW,
  LIVE_BLUR_MOVE,
  LIVE_BLUR_SHIFT,
  LIVE_BLUR_RESIZE,
  LIVE_BLUR_COVER,
  LIVE_BLUR_UNCOVER,
  LIVE_BLUR_COVER_ALL,
  LIVE_BLUR_UNCOVER_ALL,
  // The upper blur moves to the output's edge, or back.
  LIVE_BLUR_UPPER_MOVE,
  LIVE_BLUR_RAISE,
  LIVE_BLUR_LOWER,
  LIVE_BLUR_BENEATH_UPPER,
  LIVE_BLUR_COMMIT_UPPER,
  LIVE_BLUR_COMMIT_LOWER,
  LIVE_BLUR_EFFECT_CHANGE,
  LIVE_BLUR_EFFECT_MOVE,
  LIVE_BLUR_EFFECT_RAISE,
  LIVE_BLUR_EFFECT_LOWER,
  LIVE_BLUR_EFFECT_OFF,
  LIVE_BLUR_EFFECT_SHADOW,
};

static bool live_blur_apply(struct fixture* fixture, struct live_blur_scene* s, enum live_blur_step step, int frame) {
  switch (step) {
  case LIVE_BLUR_SURFACE:
    break;
  case LIVE_BLUR_FAR: {
    const float color[4] = {0.1f, 0.9f, 0.9f, 1};
    wlr_scene_rect_set_color(s->far, color);
    break;
  }
  case LIVE_BLUR_NEAR:
  case LIVE_BLUR_NEAR_EVERY: {
    const float shade = s->near->color[0] > 0.5f ? 0.35f : 0.63f;
    const float color[4] = {shade, shade, 0.07f, 0.7f};
    wlr_scene_rect_set_color(s->near, color);
    break;
  }
  case LIVE_BLUR_WINDOW: {
    // The window's own color: only the hole changes, inside the damage.
    const float color[4] = {0.5f, 0.2f, 0.1f, 1};
    const struct wlr_box hole = {.x = 1, .y = 6, .width = 3, .height = 3};
    struct wlr_buffer* buffer = create_mask_window_buffer(fixture, 12, 10, color, hole);
    if (buffer == NULL) {
      return false;
    }
    pixman_region32_t damage;
    pixman_region32_init_rect(&damage, 0, 5, 6, 5);
    wlr_scene_buffer_set_buffer_with_damage(s->window, buffer, &damage);
    pixman_region32_fini(&damage);
    wlr_buffer_drop(buffer);
    break;
  }
  case LIVE_BLUR_MOVE:
    wlr_scene_node_set_position(&s->layer->node, 25, 18);
    break;
  case LIVE_BLUR_SHIFT:
    // The blur and its surface move within their layer: no damage reaches the blur from beneath.
    wlr_scene_node_set_position(&s->blur->node, 1, 1);
    wlr_scene_node_set_position(&s->surface->node, 1, 1);
    break;
  case LIVE_BLUR_RESIZE:
    wlr_scene_blur_set_size(s->blur, 24, 14);
    break;
  case LIVE_BLUR_COVER:
    // An opaque rect above, inside the blur's reach but off its box.
    wlr_scene_node_set_position(&s->cover->node, 20, 33);
    break;
  case LIVE_BLUR_UNCOVER:
    wlr_scene_node_set_position(&s->cover->node, 0, 44);
    break;
  case LIVE_BLUR_COVER_ALL:
    // An opaque rect over the lower blur and the rect beneath it; the upper blur stays visible beside it.
    wlr_scene_node_set_position(&s->cover_all->node, 12, 12);
    break;
  case LIVE_BLUR_UNCOVER_ALL:
    wlr_scene_node_set_position(&s->cover_all->node, 0, -40);
    break;
  case LIVE_BLUR_UPPER_MOVE: {
    struct wlr_scene_node* layer = &s->upper->node.parent->node;
    const bool away = layer->y < 0;
    wlr_scene_node_set_position(layer, 36, away ? 20 : -18);
    break;
  }
  case LIVE_BLUR_RAISE:
    // A rect beneath the blur moves above it: it leaves the backdrop without changing itself.
    wlr_scene_node_raise_to_top(&s->near->node);
    break;
  case LIVE_BLUR_LOWER:
    wlr_scene_node_lower_to_bottom(&s->near->node);
    break;
  case LIVE_BLUR_BENEATH_UPPER: {
    const float color[4] = {0.8f, 0.4f, 0.1f, 1};
    wlr_scene_rect_set_color(s->beneath_upper, color);
    break;
  }
  case LIVE_BLUR_COMMIT_UPPER:
    s->commit_upper = true;
    break;
  case LIVE_BLUR_COMMIT_LOWER:
    s->commit_upper = false;
    break;
  case LIVE_BLUR_EFFECT_CHANGE:
    s->border_parameters.uniforms[0].floats[0] = 0.4f;
    wlr_scene_node_set_animation(
        &s->bordered->node, FX_SLOT_BORDER_EFFECT,
        scene_animation_get(&s->bordered->node)->shaders[FX_SLOT_BORDER_EFFECT], &s->border_parameters
    );
    break;
  case LIVE_BLUR_EFFECT_MOVE:
    wlr_scene_node_set_position(&s->bordered->node, 6, 14);
    break;
  case LIVE_BLUR_EFFECT_RAISE:
    wlr_scene_node_raise_to_top(&s->bordered->node);
    break;
  case LIVE_BLUR_EFFECT_LOWER:
    wlr_scene_node_place_below(&s->bordered->node, &s->layer->node);
    break;
  case LIVE_BLUR_EFFECT_SHADOW: {
    const float clear[4] = {0};
    wlr_scene_rect_set_color(s->caster, clear);
    break;
  }
  case LIVE_BLUR_EFFECT_OFF:
    wlr_scene_node_set_animation(&s->bordered->node, FX_SLOT_BORDER_EFFECT, NULL, NULL);
    break;
  }
  return live_blur_surface_commit(fixture, s, frame);
}

// A live blur samples what lies beneath it. A translucent surface above the blur that commits every frame, as a
// notification does, leaves that backdrop alone, so the blur composites the level it kept instead of blurring
// again. Every frame must match the same scene drawn without kept levels pixel for pixel: while only the surface
// commits, when something beneath changes, when the blur moves or resizes, and when content above covers part of
// its reach or a rect beneath it is restacked above it.
static bool test_live_blur_cache(struct fixture* fixture) {
  static const struct {
    enum live_blur_step step;
    const char* name;
    // 1: the cached scene composites its kept level by the step's last frame; 0: not in its first frame;
    // -1: either. An upper blur keeps no pixel that reads the texels a blur beneath it keeps.
    int reuse;
    // Only with the upper blur.
    bool upper;
    // Only with the border effect.
    bool effect;
  } steps[] = {
      {LIVE_BLUR_SURFACE, "surface commit", 1, false},
      {LIVE_BLUR_SURFACE, "surface commit", 1, false},
      {LIVE_BLUR_FAR, "change out of reach", 1, false},
      {LIVE_BLUR_SURFACE, "surface commit", 1, false},
      {LIVE_BLUR_NEAR, "change beneath", 0, false},
      {LIVE_BLUR_SURFACE, "surface commit", 1, false},
      {LIVE_BLUR_WINDOW, "window beneath", 0, false},
      {LIVE_BLUR_SURFACE, "surface commit", 1, false},
      // Stores that go to waste pause storing; reuse resumes within a pause once the backdrop holds still.
      {LIVE_BLUR_NEAR_EVERY, "beneath every frame", 0, false},
      {LIVE_BLUR_NEAR_EVERY, "beneath every frame", 0, false},
      {LIVE_BLUR_NEAR_EVERY, "beneath every frame", 0, false},
      {LIVE_BLUR_NEAR_EVERY, "beneath every frame", 0, false},
      {LIVE_BLUR_SURFACE, "surface commit after", -1, false},
      {LIVE_BLUR_SURFACE, "surface commit after", -1, false},
      {LIVE_BLUR_SURFACE, "surface commit after", -1, false},
      {LIVE_BLUR_SURFACE, "surface commit after", 1, false},
      {LIVE_BLUR_COMMIT_UPPER, "upper commits", -1, true},
      {LIVE_BLUR_SURFACE, "upper commits", -1, true},
      // Beneath the lower blur near the upper one: the lower blur keeps texels the upper one read.
      {LIVE_BLUR_NEAR, "change beneath both", 0, true},
      {LIVE_BLUR_SURFACE, "upper commits", -1, true},
      {LIVE_BLUR_COMMIT_LOWER, "lower commits", -1, true},
      {LIVE_BLUR_MOVE, "move", 0, false},
      {LIVE_BLUR_SURFACE, "surface commit", 1, false},
      {LIVE_BLUR_SHIFT, "shift within layer", 0, false},
      {LIVE_BLUR_SURFACE, "surface commit", 1, false},
      {LIVE_BLUR_RESIZE, "resize", 0, false},
      {LIVE_BLUR_SURFACE, "surface commit", 1, false},
      {LIVE_BLUR_COVER, "opaque above", 0, false},
      {LIVE_BLUR_SURFACE, "surface commit covered", 0, false},
      {LIVE_BLUR_UNCOVER, "uncover", 0, false},
      {LIVE_BLUR_SURFACE, "surface commit", 1, false},
      // Changes beneath a covered blur are culled and damage nothing.
      {LIVE_BLUR_UPPER_MOVE, "upper out of reach", -1, true},
      {LIVE_BLUR_SURFACE, "surface commit", 1, true},
      {LIVE_BLUR_COMMIT_UPPER, "upper commits", -1, true},
      {LIVE_BLUR_COVER_ALL, "lower covered", -1, true},
      {LIVE_BLUR_NEAR, "change beneath covered", -1, true},
      {LIVE_BLUR_COMMIT_LOWER, "lower commits covered", -1, true},
      {LIVE_BLUR_UNCOVER_ALL, "lower uncovered", 0, true},
      {LIVE_BLUR_UPPER_MOVE, "upper back", -1, true},
      {LIVE_BLUR_SURFACE, "surface commit", 1, true},
      {LIVE_BLUR_RAISE, "raise above", 0, false},
      {LIVE_BLUR_SURFACE, "surface commit", 1, false},
      {LIVE_BLUR_LOWER, "lower beneath", 0, false},
      {LIVE_BLUR_SURFACE, "surface commit", 1, false},
      {LIVE_BLUR_BENEATH_UPPER, "beneath upper", 1, false},
      {LIVE_BLUR_SURFACE, "surface commit", 1, false},
      // A still border effect beneath changes the backdrop only with its parameters, position, stacking, or removal.
      {LIVE_BLUR_EFFECT_CHANGE, "effect parameter", 0, false, true},
      {LIVE_BLUR_SURFACE, "surface commit", 1, false, true},
      {LIVE_BLUR_EFFECT_MOVE, "effect moves", 0, false, true},
      {LIVE_BLUR_SURFACE, "surface commit", 1, false, true},
      {LIVE_BLUR_EFFECT_RAISE, "effect raised above", 0, false, true},
      {LIVE_BLUR_SURFACE, "surface commit", -1, false, true},
      {LIVE_BLUR_EFFECT_LOWER, "effect lowered beneath", 0, false, true},
      {LIVE_BLUR_SURFACE, "surface commit", 1, false, true},
      {LIVE_BLUR_EFFECT_OFF, "effect removed", 0, false, true},
      {LIVE_BLUR_SURFACE, "surface commit", 1, false, true},
      // Only the shadow reaches the blur, not the content it follows.
      {LIVE_BLUR_EFFECT_SHADOW, "cast shadow changes", 0, false, true},
      {LIVE_BLUR_SURFACE, "surface commit", 1, false, true},
  };
  // Fractional and integer scales and rotations: the kept pixels and texels live in buffer coordinates.
  static const struct live_blur_output outputs[] = {
      {"1x", 64, 48, 1.0f, WL_OUTPUT_TRANSFORM_NORMAL},
      {"4/3", 86, 64, 4.0f / 3.0f, WL_OUTPUT_TRANSFORM_NORMAL},
      {"2x", 128, 96, 2.0f, WL_OUTPUT_TRANSFORM_NORMAL},
      {"90", 48, 64, 1.0f, WL_OUTPUT_TRANSFORM_90},
      {"4/3 270", 64, 86, 4.0f / 3.0f, WL_OUTPUT_TRANSFORM_270},
      {"2x flipped-180", 128, 96, 2.0f, WL_OUTPUT_TRANSFORM_FLIPPED_180},
  };
  struct fx_effect_shader* border_effect = fx_effect_shader_create(
      fixture->renderer, FX_EFFECT_BORDER,
      "uniform float glow;\n"
      "vec4 border(vec2 uv) {\n"
      "  float d = max(umbriel_border_distance(uv), 0.0);\n"
      "  float a = glow * clamp(1.0 - d / 6.0, 0.0, 1.0);\n"
      "  return vec4(a, a * 0.5, 0.0, a);\n"
      "}",
      "live-blur-border"
  );
  bool ok = check(border_effect != NULL, "live blur border program");
  const int output_count = (int)(sizeof(outputs) / sizeof(outputs[0]));
  for (int run = 0; ok && run < output_count * 8; ++run) {
    const struct live_blur_output* geometry = &outputs[run / 8];
    const bool effect = run % 8 >= 4;
    const bool linear = run % 2 == 1;
    const bool upper = run % 4 >= 2;
    struct wlr_color_transform* transform =
        linear ? wlr_color_transform_init_linear_to_inverse_eotf(WLR_COLOR_TRANSFER_FUNCTION_SRGB) : NULL;
    struct live_blur_scene cached, reference;
    ok &= check(
        live_blur_scene_init(fixture, &cached, geometry, true, upper, effect ? border_effect : NULL)
            && live_blur_scene_init(fixture, &reference, geometry, false, upper, effect ? border_effect : NULL),
        "live blur scenes"
    );
    const int pixel_count = geometry->width * geometry->height;
    uint8_t* got = calloc((size_t)pixel_count, 4);
    uint8_t* want = calloc((size_t)pixel_count, 4);
    ok &= check(got != NULL && want != NULL, "live blur pixels allocated");
    // Seed both swapchains with full frames.
    for (int frame = 0; ok && frame < 3; ++frame) {
      ok &= check(
          live_blur_scene_render(fixture, &cached, transform, got)
              && live_blur_scene_render(fixture, &reference, transform, want),
          "seed frames render"
      );
    }
    const int step_count = (int)(sizeof(steps) / sizeof(steps[0]));
    // Each step runs three frames, so all three swapchain buffers see it.
    for (int i = 0; ok && i < step_count * 3; ++i) {
      const int index = i / 3;
      if ((steps[index].upper && !upper) || (steps[index].effect && !effect)) {
        continue;
      }
      const enum live_blur_step step =
          i % 3 == 0 || steps[index].step == LIVE_BLUR_NEAR_EVERY ? steps[index].step : LIVE_BLUR_SURFACE;
      ok &= check(
          live_blur_apply(fixture, &cached, step, i) && live_blur_apply(fixture, &reference, step, i),
          "live blur step applies"
      );
      const size_t reuses = live_blur_reuses(cached.scene_output);
      ok &= check(
          live_blur_scene_render(fixture, &cached, transform, got)
              && live_blur_scene_render(fixture, &reference, transform, want),
          "live blur step frames render"
      );
      const bool reused = live_blur_reuses(cached.scene_output) > reuses;
      // Off by one step at most: bilinear weights round differently when the redrawn rectangles differ, which
      // separates a fresh partial repaint from a full one in the same way.
      size_t mismatches = 0;
      int first = -1;
      for (int p = 0; p < pixel_count; ++p) {
        for (int c = 0; c < 4; ++c) {
          if (abs(got[p * 4 + c] - want[p * 4 + c]) > 1) {
            if (mismatches++ == 0) {
              first = p;
            }
            break;
          }
        }
      }
      if (mismatches != 0) {
        fprintf(
            stderr,
            "live blur %s linear=%d upper=%d effect=%d step %d (%s) frame %d: %zu pixels differ, first at %d,%d\n",
            geometry->name, linear, upper, effect, index, steps[index].name, i % 3, mismatches, first % geometry->width,
            first / geometry->width
        );
      }
      ok &= check(mismatches == 0, "kept live blur matches a fresh blur");
      if (i % 3 == 0 && steps[index].reuse == 0 && reused) {
        fprintf(
            stderr, "live blur %s linear=%d upper=%d effect=%d step %d (%s) reused its kept level\n", geometry->name,
            linear, upper, effect, index, steps[index].name
        );
        ok = false;
      }
      if (i % 3 == 2 && steps[index].reuse == 1 && !reused) {
        fprintf(
            stderr,
            "live blur %s linear=%d upper=%d effect=%d step %d (%s) blurred again although nothing beneath changed\n",
            geometry->name, linear, upper, effect, index, steps[index].name
        );
        ok = false;
      }
    }
    free(got);
    free(want);
    live_blur_scene_finish(&cached);
    live_blur_scene_finish(&reference);
    if (transform != NULL) {
      wlr_color_transform_unref(transform);
    }
  }
  fx_effect_shader_unref(border_effect);
  return ok;
}

// A reused blur beneath another one: the padding of the upper blur can reach pixels the lower one did not keep, and
// the upper one samples them. The lower blur keeps only its right side while content beneath its left side changes on
// every frame; then content between the two changes, out of reach of the left side.
static bool live_blur_unkept_padding(struct fixture* fixture, int frames, int changes) {
  static const struct live_blur_output geometry = {"padding", 160, 64, 1.0f, WL_OUTPUT_TRANSFORM_NORMAL};
  struct live_blur_scene s;
  if (!check(live_blur_output_init(fixture, &s, &geometry, true), "overlapping live blur scene")) {
    live_blur_scene_finish(&s);
    return false;
  }
  wlr_scene_set_blur_data(s.scene, 3, 2, 0.0f, 1.0f, 1.0f, 1.0f);
  const float gray[4] = {0.5f, 0.5f, 0.5f, 1};
  wlr_scene_rect_create(&s.scene->tree, 160, 64, gray);
  struct wlr_scene_rect* pane = wlr_scene_rect_create(&s.scene->tree, 48, 64, gray);
  struct wlr_scene_blur* lower = wlr_scene_blur_create(&s.scene->tree, 90, 32);
  wlr_scene_node_set_position(&lower->node, 20, 16);
  // Translucent: opaque content in its reach would keep the lower blur from storing.
  const float blue[4] = {0, 0, 0.7f, 0.7f}, green[4] = {0, 0.7f, 0, 0.7f};
  struct wlr_scene_rect* between = wlr_scene_rect_create(&s.scene->tree, 4, 4, blue);
  wlr_scene_node_set_position(&between->node, 112, 30);
  // Beside the lower blur and only in the upper one's backdrop, so the kept texels of the two differ here.
  const float white[4] = {0.9f, 0.9f, 0.9f, 0.9f};
  struct wlr_scene_rect* mark = wlr_scene_rect_create(&s.scene->tree, 40, 16, white);
  wlr_scene_node_set_position(&mark->node, 38, 0);
  struct wlr_scene_blur* upper = wlr_scene_blur_create(&s.scene->tree, 110, 44);
  wlr_scene_node_set_position(&upper->node, 40, 10);

  uint8_t* got = calloc(160 * 64, 4);
  uint8_t* want = calloc(160 * 64, 4);
  bool ok = check(got != NULL && want != NULL, "overlapping live blur pixels allocated");
  for (int frame = 0; ok && frame < frames; ++frame) {
    const float shade = 0.03f * (float)frame;
    wlr_scene_rect_set_color(pane, (float[4]){shade, shade, shade, 1});
    ok &= check(live_blur_scene_render(fixture, &s, NULL, got), "changes beneath the lower blur render");
  }
  bool reused = false;
  for (int change = 0; ok && change < changes; ++change) {
    wlr_scene_rect_set_color(between, change % 2 == 0 ? green : blue);
    const size_t reuses = live_blur_reuses(s.scene_output);
    ok &= check(live_blur_scene_render(fixture, &s, NULL, got), "the change between the blurs renders");
    reused = live_blur_reuses(s.scene_output) > reuses;
  }
  // By then a pause in storing has ended, and the lower blur has kept the padding too.
  ok &= check(changes < 11 || reused, "the lower blur is reused again");
  scene_output_damage_whole(s.scene_output);
  ok &= check(live_blur_scene_render(fixture, &s, NULL, want), "a full repaint renders");
  int largest = 0;
  for (int i = 0; ok && i < 160 * 64 * 4; ++i) {
    const int difference = abs(got[i] - want[i]);
    largest = difference > largest ? difference : largest;
  }
  if (largest > 1) {
    fprintf(
        stderr, "live blur padding after %d frames, %d changes: up to %d off a full repaint\n", frames, changes, largest
    );
  }
  ok &= check(largest <= 1, "the upper blur samples only current pixels of the lower one");
  free(got);
  free(want);
  live_blur_scene_finish(&s);
  return ok;
}

// How far the last frame of a partially repainted scene is off a full repaint, or -1 when rendering fails.
static int live_blur_off_full_repaint(struct fixture* fixture, struct live_blur_scene* s, const uint8_t* got) {
  const int size = s->width * s->height * 4;
  uint8_t* want = calloc((size_t)size, 1);
  scene_output_damage_whole(s->scene_output);
  int largest = want != NULL && live_blur_scene_render(fixture, s, NULL, want) ? 0 : -1;
  for (int i = 0; largest >= 0 && i < size; ++i) {
    const int difference = abs(got[i] - want[i]);
    largest = difference > largest ? difference : largest;
  }
  free(want);
  return largest;
}

// Two overlapping live blurs in a small scene, or one with a clip region. Content changes beneath them, then a
// translucent rect above them changes, so they are reused where they kept their blur.
static bool live_blur_overlap(struct fixture* fixture) {
  enum { TAKEN_TEXELS, SMALLER_REACH, NARROW_RADIUS, CLIPPED };
  static const struct {
    const char* name;
    struct live_blur_output output;
    int passes, radius;
    struct wlr_box lower, upper, pane, stripe, above;
    // Below 1, the upper blur samples less far than the lower one.
    float upper_strength;
    // Frames that change the pane first, then frames that change the rect above, and how often those must reuse.
    int frames, changes, reuses;
  } cases[] = {
      // The lower blur stores while the upper one is reused.
      [TAKEN_TEXELS] =
          {"taken texels",
           {"", 160, 64, 1.0f, WL_OUTPUT_TRANSFORM_NORMAL},
           2,
           3,
           {20, 16, 50, 32},
           {60, 10, 90, 44},
           {0, 0, 60, 64},
           {100, 0, 20, 64},
           {72, 30, 4, 4},
           1.0f,
           4,
           7,
           1},
      // The upper blur redraws what the reused lower one adds to the damage.
      [SMALLER_REACH] =
          {"smaller reach",
           {"", 160, 64, 1.0f, WL_OUTPUT_TRANSFORM_NORMAL},
           2,
           1,
           {10, 8, 140, 48},
           {20, 12, 120, 40},
           {0, 0, 60, 64},
           {76, 0, 6, 64},
           {64, 30, 4, 4},
           0.5f,
           3,
           7,
           1},
      // A partial store beside kept texels.
      [NARROW_RADIUS] =
          {"narrow radius",
           {"", 160, 64, 1.0f, WL_OUTPUT_TRANSFORM_NORMAL},
           1,
           1,
           {10, 8, 140, 48},
           {0},
           {41, 0, 7, 64},
           {48, 0, 6, 64},
           {30, 20, 40, 20},
           1.0f,
           3,
           1,
           1},
      // A clip region whose edges fall between pixels.
      [CLIPPED] = {
          "clipped",
          {"", 160, 64, 4.0f / 3.0f, WL_OUTPUT_TRANSFORM_NORMAL},
          2,
          2,
          {10, 8, 90, 32},
          {0},
          {0, 0, 20, 48},
          {60, 0, 6, 48},
          {40, 20, 4, 4},
          1.0f,
          3,
          20,
          20
      },
  };
  bool ok = true;
  for (size_t c = 0; ok && c < sizeof(cases) / sizeof(cases[0]); ++c) {
    struct live_blur_scene s;
    ok &= check(live_blur_output_init(fixture, &s, &cases[c].output, true), "live blur overlap scene");
    uint8_t* got = calloc((size_t)(s.width * s.height), 4);
    ok &= check(got != NULL, "live blur overlap pixels allocated");
    if (!ok) {
      free(got);
      live_blur_scene_finish(&s);
      break;
    }
    wlr_scene_set_blur_data(s.scene, cases[c].passes, (float)cases[c].radius, 0, 1, 1, 1);
    const struct wlr_box* boxes[] = {&cases[c].pane, &cases[c].stripe, &cases[c].above};
    const float colors[][4] = {{0.2f, 0.2f, 0.2f, 1}, {0, 0, 1, 1}, {0.4f, 0, 0, 0.4f}};
    struct wlr_scene_rect* rects[3];
    wlr_scene_rect_create(&s.scene->tree, 160, 64, (const float[4]){0.7f, 0.7f, 0.7f, 1});
    struct wlr_scene_blur* upper = NULL;
    for (int i = 0; i < 3; ++i) {
      if (i == 2) {
        struct wlr_scene_blur* lower =
            wlr_scene_blur_create(&s.scene->tree, cases[c].lower.width, cases[c].lower.height);
        wlr_scene_node_set_position(&lower->node, cases[c].lower.x, cases[c].lower.y);
        if (c == CLIPPED) {
          pixman_region32_t clip;
          pixman_region32_init_rect(&clip, 1, 1, 83, 27);
          ok &= check(wlr_scene_node_set_clip_region(&lower->node, &clip), "live blur clip region");
          pixman_region32_fini(&clip);
        }
        if (!wlr_box_empty(&cases[c].upper)) {
          upper = wlr_scene_blur_create(&s.scene->tree, cases[c].upper.width, cases[c].upper.height);
          wlr_scene_node_set_position(&upper->node, cases[c].upper.x, cases[c].upper.y);
          wlr_scene_blur_set_strength(upper, cases[c].upper_strength);
          wlr_scene_node_set_enabled(&upper->node, false);
        }
      }
      rects[i] = wlr_scene_rect_create(&s.scene->tree, boxes[i]->width, boxes[i]->height, colors[i]);
      wlr_scene_node_set_position(&rects[i]->node, boxes[i]->x, boxes[i]->y);
    }
    for (int frame = 0; ok && frame < cases[c].frames; ++frame) {
      const float shade = 0.2f * (float)(frame + 1);
      wlr_scene_rect_set_color(rects[0], (const float[4]){shade, shade, shade, 1});
      ok &= check(live_blur_scene_render(fixture, &s, NULL, got), "changes beneath the live blurs render");
    }
    if (upper != NULL) {
      wlr_scene_node_set_enabled(&upper->node, true);
      ok &= check(live_blur_scene_render(fixture, &s, NULL, got), "the upper live blur appears");
    }
    const size_t reuses = live_blur_reuses(s.scene_output);
    for (int change = 0; ok && change < cases[c].changes; ++change) {
      wlr_scene_rect_set_color(rects[2], change % 2 ? colors[2] : (const float[4]){0, 0.4f, 0, 0.4f});
      ok &= check(live_blur_scene_render(fixture, &s, NULL, got), "changes above the live blurs render");
    }
    const int reused = (int)(live_blur_reuses(s.scene_output) - reuses);
    const int off = ok ? live_blur_off_full_repaint(fixture, &s, got) : -1;
    ok &= check(reused >= cases[c].reuses, "unchanged live blurs are reused");
    ok &= check(off >= 0 && off <= 1, "overlapping live blurs match a full repaint");
    if (!ok) {
      fprintf(stderr, "live blur %s: %d reuses, up to %d off a full repaint\n", cases[c].name, reused, off);
    }
    free(got);
    live_blur_scene_finish(&s);
  }
  return ok;
}

// What the upper of two live blurs keeps depends on the lower one: on what that one samples, and on whether it blurs
// again. Full-height bars change beneath, between and above the two.
static bool live_blur_through_lower(struct fixture* fixture) {
  static const struct {
    const char* name;
    int passes, radius;
    // Horizontal position and width.
    int lower[2], upper[2], pane[2], bar[2], above[2];
    float lower_strength;
    // The bar lies between the blurs and changes with the pane, instead of beneath both unchanged.
    bool between;
    int changes;
  } cases[] = {
      // The bar hides what the lower blur samples, so that one reads the previous frame while the upper one stores.
      {"covered backdrop", 3, 3, {0, 125}, {85, 80}, {80, 40}, {120, 10}, {125, 4}, 1.0f, true, 3},
  };
  static const struct live_blur_output geometry = {"bars", 160, 64, 1.0f, WL_OUTPUT_TRANSFORM_NORMAL};
  static const float black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1};
  static const float red[4] = {0.4f, 0, 0, 0.4f}, green[4] = {0, 0.4f, 0, 0.4f};
  bool ok = true;
  for (size_t c = 0; ok && c < sizeof(cases) / sizeof(cases[0]); ++c) {
    struct live_blur_scene s;
    uint8_t* got = calloc(160 * 64, 4);
    ok &= check(live_blur_output_init(fixture, &s, &geometry, true) && got != NULL, "live blur bars scene");
    if (!ok) {
      free(got);
      live_blur_scene_finish(&s);
      break;
    }
    wlr_scene_set_blur_data(s.scene, cases[c].passes, (float)cases[c].radius, 0, 1, 1, 1);
    struct wlr_scene_tree* tree = &s.scene->tree;
    wlr_scene_rect_create(tree, 160, 64, (const float[4]){0.7f, 0.7f, 0.7f, 1});
    struct wlr_scene_rect* pane = wlr_scene_rect_create(tree, cases[c].pane[1], 64, white);
    wlr_scene_node_set_position(&pane->node, cases[c].pane[0], 0);
    struct wlr_scene_rect* bar = wlr_scene_rect_create(tree, cases[c].bar[1], 64, black);
    wlr_scene_node_set_position(&bar->node, cases[c].bar[0], 0);
    struct wlr_scene_blur* lower = wlr_scene_blur_create(tree, cases[c].lower[1], 48);
    wlr_scene_node_set_position(&lower->node, cases[c].lower[0], 8);
    wlr_scene_blur_set_strength(lower, cases[c].lower_strength);
    if (cases[c].between) {
      wlr_scene_node_raise_to_top(&bar->node);
    }
    struct wlr_scene_blur* upper = wlr_scene_blur_create(tree, cases[c].upper[1], 48);
    wlr_scene_node_set_position(&upper->node, cases[c].upper[0], 8);
    struct wlr_scene_rect* above = wlr_scene_rect_create(tree, cases[c].above[1], 48, red);
    wlr_scene_node_set_position(&above->node, cases[c].above[0], 8);
    for (int frame = 0; ok && frame < 3; ++frame) {
      const float shade = 0.2f * (float)(frame + 1);
      wlr_scene_rect_set_color(pane, (const float[4]){shade, shade, shade, 1});
      if (cases[c].between && frame == 2) {
        wlr_scene_rect_set_color(bar, white);
      }
      ok &= check(live_blur_scene_render(fixture, &s, NULL, got), "changes beneath the live blurs render");
    }
    for (int change = 0; ok && change < cases[c].changes; ++change) {
      wlr_scene_rect_set_color(above, change % 2 ? red : green);
      ok &= check(live_blur_scene_render(fixture, &s, NULL, got), "changes above the live blurs render");
    }
    const int off = ok ? live_blur_off_full_repaint(fixture, &s, got) : -1;
    ok &= check(off >= 0 && off <= 1, "an upper live blur follows the lower one");
    if (!ok) {
      fprintf(stderr, "live blur %s: up to %d off a full repaint\n", cases[c].name, off);
    }
    free(got);
    live_blur_scene_finish(&s);
  }
  return ok;
}

// The padding of an upper blur makes a reused weaker blur beneath it blur again, which redraws more of the upper one.
// That one samples further than the lower one, so its padding has to grow too.
static bool live_blur_weaker_lower(struct fixture* fixture) {
  static const struct live_blur_output geometry = {"weaker lower", 160, 64, 2.0f, WL_OUTPUT_TRANSFORM_NORMAL};
  static const float beneath_colors[][4] = {
      {0.8f, 0.56f, 0.24f, 0.8f}, {0.72f, 0.56f, 0.16f, 0.8f}, {0.72f, 0, 0.48f, 0.8f}
  };
  struct live_blur_scene s;
  uint8_t* got = calloc(160 * 64, 4);
  if (!check(live_blur_output_init(fixture, &s, &geometry, true) && got != NULL, "weaker lower live blur scene")) {
    free(got);
    live_blur_scene_finish(&s);
    return false;
  }
  wlr_scene_set_blur_data(s.scene, 2, 3, 0, 1, 1, 1);
  struct wlr_scene_tree* tree = &s.scene->tree;
  wlr_scene_rect_create(tree, 80, 32, (const float[4]){0.5f, 0.45f, 0.4f, 1});
  struct wlr_scene_rect* beneath = wlr_scene_rect_create(tree, 14, 8, (const float[4]){0.48f, 0.56f, 0.24f, 0.8f});
  wlr_scene_node_set_position(&beneath->node, 60, 1);
  struct wlr_scene_blur* lower = wlr_scene_blur_create(tree, 65, 27);
  wlr_scene_node_set_position(&lower->node, 37, 3);
  wlr_scene_blur_set_strength(lower, 0.25f);
  wlr_scene_node_set_enabled(&lower->node, false);
  struct wlr_scene_blur* upper = wlr_scene_blur_create(tree, 74, 30);
  wlr_scene_node_set_position(&upper->node, 5, 2);
  struct wlr_scene_rect* above = wlr_scene_rect_create(tree, 36, 16, (const float[4]){0.1f, 0.05f, 0.35f, 0.5f});
  wlr_scene_node_set_position(&above->node, 1, 9);
  bool ok = check(live_blur_scene_render(fixture, &s, NULL, got), "the upper live blur renders");
  wlr_scene_node_set_enabled(&lower->node, true);
  ok &= check(live_blur_scene_render(fixture, &s, NULL, got), "the lower live blur appears");
  for (int i = 0; ok && i < 3; ++i) {
    wlr_scene_rect_set_color(beneath, beneath_colors[i]);
    ok &= check(live_blur_scene_render(fixture, &s, NULL, got), "changes beneath the live blurs render");
  }
  wlr_scene_rect_set_color(above, (const float[4]){0.05f, 0.25f, 0.15f, 0.5f});
  ok = ok && check(live_blur_scene_render(fixture, &s, NULL, got), "a change above the live blurs renders");
  const int off = ok ? live_blur_off_full_repaint(fixture, &s, got) : -1;
  if (off > 1) {
    fprintf(stderr, "live blur above a weaker one: up to %d off a full repaint\n", off);
  }
  ok = check(off >= 0 && off <= 1, "the padding of the upper live blur grows with the lower one");
  free(got);
  live_blur_scene_finish(&s);
  return ok;
}

// Blurs that were shown once and are hidden now, as on other workspaces, leave their slots to the visible one.
static bool live_blur_hidden_slots(struct fixture* fixture) {
  static const struct live_blur_output geometry = {"hidden", 64, 48, 1.0f, WL_OUTPUT_TRANSFORM_NORMAL};
  static const float gray[4] = {0.5f, 0.5f, 0.5f, 1}, red[4] = {0.4f, 0, 0, 0.4f}, green[4] = {0, 0.4f, 0, 0.4f};
  struct live_blur_scene s;
  uint8_t* got = calloc(64 * 48, 4);
  bool ok = check(live_blur_output_init(fixture, &s, &geometry, true) && got != NULL, "hidden live blurs scene");
  if (ok) {
    wlr_scene_set_blur_data(s.scene, 2, 2, 0, 1, 1, 1);
    struct wlr_scene_tree* tree = &s.scene->tree;
    wlr_scene_rect_create(tree, 64, 48, gray);
    for (int i = 0; ok && i < 32; ++i) {
      struct wlr_scene_blur* hidden = wlr_scene_blur_create(tree, 20, 20);
      ok &= check(live_blur_scene_render(fixture, &s, NULL, got), "a live blur renders before it is hidden");
      wlr_scene_node_set_enabled(&hidden->node, false);
    }
    wlr_scene_blur_create(tree, 30, 30);
    struct wlr_scene_rect* above = wlr_scene_rect_create(tree, 4, 4, red);
    ok = ok && check(live_blur_scene_render(fixture, &s, NULL, got), "the visible live blur renders");
    wlr_scene_rect_set_color(above, green);
    ok = ok && check(live_blur_scene_render(fixture, &s, NULL, got), "a change above the live blur renders");
    ok = ok && check(live_blur_reuses(s.scene_output) > 0, "hidden live blurs leave their slots to a visible one");
  }
  free(got);
  live_blur_scene_finish(&s);
  return ok;
}

int main(int argc, char* argv[]) {
  if (argc != 2) {
    fprintf(stderr, "usage: %s CASE\n", argv[0]);
    return EXIT_FAILURE;
  }
  struct fixture fixture;
  if (!fixture_init(&fixture)) {
    fprintf(stderr, "SKIP: no FP16-capable DRM render node\n");
    fixture_finish(&fixture);
    return 77;
  }
  bool ok;
  if (strcmp(argv[1], "capture-scheduling") == 0) {
    ok = test_capture_scheduling(&fixture);
  } else if (strcmp(argv[1], "workspace-reveal") == 0) {
    ok = test_workspace_reveal(&fixture);
    ok &= test_workspace_pair(&fixture);
  } else if (strcmp(argv[1], "kinds") == 0) {
    ok = test_kinds(&fixture);
  } else if (strcmp(argv[1], "reads") == 0) {
    ok = test_reads(&fixture);
  } else if (strcmp(argv[1], "uniforms") == 0) {
    ok = test_uniforms(&fixture);
  } else if (strcmp(argv[1], "long-running-trig") == 0) {
    ok = test_long_running_trig(&fixture);
  } else if (strcmp(argv[1], "expand") == 0) {
    ok = test_expand(&fixture);
    ok &= test_expand_feedback(&fixture);
  } else if (strcmp(argv[1], "renderer-destroy") == 0) {
    ok = test_renderer_destroy(&fixture);
  } else if (strcmp(argv[1], "persistent-scene") == 0) {
    ok = test_persistent_scene(&fixture);
  } else if (strcmp(argv[1], "direct-scanout-occluded") == 0) {
    ok = test_direct_scanout_occluded(&fixture);
  } else if (strcmp(argv[1], "occlusion") == 0) {
    ok = test_occlusion(&fixture);
  } else if (strcmp(argv[1], "background-clear") == 0) {
    ok = test_background_clear(&fixture);
  } else if (strcmp(argv[1], "fractional-geometry") == 0) {
    ok = test_fractional_geometry(&fixture);
  } else if (strcmp(argv[1], "fractional-snapshot") == 0) {
    ok = test_fractional_snapshot(&fixture);
  } else if (strcmp(argv[1], "fractional-occlusion") == 0) {
    ok = test_fractional_occlusion(&fixture);
  } else if (strcmp(argv[1], "fractional-viewport") == 0) {
    ok = test_fractional_viewport(&fixture);
  } else if (strcmp(argv[1], "continuous-sampling") == 0) {
    ok = test_continuous_sampling(&fixture);
  } else if (strcmp(argv[1], "composite-window-slide") == 0) {
    ok = test_composite_window_slide(&fixture);
  } else if (strcmp(argv[1], "continuous-border") == 0) {
    ok = test_continuous_border(&fixture);
  } else if (strcmp(argv[1], "damage-confinement") == 0) {
    ok = test_damage_confinement(&fixture);
  } else if (strcmp(argv[1], "whole-box-invalidation") == 0) {
    ok = test_whole_box_invalidation(&fixture);
  } else if (strcmp(argv[1], "kept-border-effect") == 0) {
    ok = test_kept_border_effect(&fixture);
  } else if (strcmp(argv[1], "cast-shadow-edge") == 0) {
    ok = test_cast_shadow_edge(&fixture);
  } else if (strcmp(argv[1], "transient-policy") == 0) {
    ok = test_transient_policy(&fixture);
  } else if (strcmp(argv[1], "margin-damage") == 0) {
    ok = test_margin_damage(&fixture);
  } else if (strcmp(argv[1], "effect-bounds") == 0) {
    ok = test_effect_bounds(&fixture);
  } else if (strcmp(argv[1], "move-margin-damage") == 0) {
    ok = test_move_margin_damage(&fixture);
  } else if (strcmp(argv[1], "offscreen-margin") == 0) {
    ok = test_offscreen_margin(&fixture);
  } else if (strcmp(argv[1], "blur-bounds") == 0) {
    ok = test_blur_bounds(&fixture);
    ok &= test_glass_inputs(&fixture);
    ok &= test_clipped_backdrop(&fixture);
  } else if (strcmp(argv[1], "blur-covered-bottom") == 0) {
    ok = test_blur_covered_bottom(&fixture);
  } else if (strcmp(argv[1], "border-color-damage") == 0) {
    ok = test_border_color_damage(&fixture) && test_border_color_smooth_corner(&fixture);
  } else if (strcmp(argv[1], "blur-mask-damage") == 0) {
    ok = test_blur_mask_damage(&fixture);
  } else if (strcmp(argv[1], "blur-mask-opaque-cover") == 0) {
    ok = test_blur_mask_opaque_cover(&fixture);
  } else if (strcmp(argv[1], "live-blur-cache") == 0) {
    ok = test_live_blur_cache(&fixture);
    // The first change alone, and enough of them for a pause in storing to end.
    ok &= live_blur_unkept_padding(&fixture, 10, 1);
    ok &= live_blur_unkept_padding(&fixture, 10, 11);
    ok &= live_blur_overlap(&fixture);
    ok &= live_blur_through_lower(&fixture);
    ok &= live_blur_weaker_lower(&fixture);
    ok &= live_blur_hidden_slots(&fixture);
  } else if (strcmp(argv[1], "border-geometry") == 0) {
    ok = test_border_geometry(&fixture);
  } else if (strcmp(argv[1], "border-geometry-tree") == 0) {
    ok = test_border_geometry_tree(&fixture);
  } else if (strcmp(argv[1], "border-light") == 0) {
    ok = test_border_light(&fixture);
  } else if (strcmp(argv[1], "border-light-capture") == 0) {
    ok = test_border_light_capture(&fixture);
  } else if (strcmp(argv[1], "border-light-hdr-low-alpha") == 0) {
    ok = test_border_light_hdr_low_alpha(&fixture);
  } else if (strcmp(argv[1], "border-light-lifecycle") == 0) {
    ok = test_border_light_lifecycle(&fixture);
  } else if (strcmp(argv[1], "border-light-motion") == 0) {
    ok = test_border_light_motion(&fixture);
  } else if (strcmp(argv[1], "visible-in-box") == 0) {
    ok = test_visible_in_box(&fixture);
  } else if (strcmp(argv[1], "in-place") == 0) {
    ok = test_in_place(&fixture);
    ok &= test_window_order(&fixture);
    ok &= test_material_passes(&fixture);
  } else if (strcmp(argv[1], "cast-shadow-damage") == 0) {
    ok = test_cast_shadow_damage(&fixture);
  } else if (strcmp(argv[1], "damage-expansion") == 0) {
    ok = test_damage_expansion(&fixture);
  } else if (strcmp(argv[1], "capture-policy") == 0) {
    ok = test_capture_policy(&fixture);
  } else if (strcmp(argv[1], "capture-policy-encoding") == 0) {
    ok = test_capture_policy_encoding(&fixture);
  } else if (strcmp(argv[1], "capture-feedback") == 0) {
    ok = test_capture_feedback(&fixture);
  } else if (strcmp(argv[1], "freeze-history") == 0) {
    ok = test_freeze_history(&fixture);
  } else if (strcmp(argv[1], "in-place-feedback") == 0) {
    ok = test_in_place_feedback(&fixture);
  } else if (strcmp(argv[1], "capture-exclusion") == 0) {
    ok = test_capture_exclusion(&fixture);
  } else if (strcmp(argv[1], "capture-composition") == 0) {
    ok = test_capture_composition(&fixture);
  } else if (strcmp(argv[1], "in-place-shape") == 0) {
    ok = test_in_place_shape(&fixture);
  } else if (strcmp(argv[1], "corner-shape") == 0) {
    ok = test_corner_shape(&fixture);
  } else if (strcmp(argv[1], "rounded-texture") == 0) {
    ok = test_rounded_texture(&fixture);
  } else if (strcmp(argv[1], "repeat-frame") == 0) {
    ok = test_repeat_frame(&fixture);
  } else if (strcmp(argv[1], "repeat-frame-scratch") == 0) {
    ok = test_repeat_frame_keeps_scratch(&fixture);
  } else if (strcmp(argv[1], "audio-spectrum") == 0) {
    ok = test_audio_spectrum(&fixture);
  } else if (strcmp(argv[1], "output-effects") == 0) {
    ok = test_output_effects(&fixture);
    ok &= test_audio_inputs(&fixture);
  } else {
    fprintf(stderr, "unknown case: %s\n", argv[1]);
    ok = false;
  }
  fixture_finish(&fixture);
  return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
