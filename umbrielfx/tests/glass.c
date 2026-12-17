// Reproducible glass comparison through the real scene/output renderer.
// Usage: glass-test SHADER|- WIDTH HEIGHT SCALE TRANSFORM PATTERN CAPTURE.ppm [frames]
// SHADER '-' selects native blur. Original shaders use no additional inputs;
// opt in for the demo using UMBRIEL_GLASS_INPUT=1.
#include "render/fx_renderer/effect.h"
#include "render_fixture.h"
#include "umbrielfx/render/effect.h"

#include <wlr/util/log.h>

static char* read_shader(const char* path) {
  FILE* file = fopen(path, "rb");
  if (!file) {
    return NULL;
  }
  if (fseek(file, 0, SEEK_END) != 0) {
    fclose(file);
    return NULL;
  }
  long size = ftell(file);
  if (size < 0 || size > 1024 * 1024) {
    fclose(file);
    return NULL;
  }
  rewind(file);
  char* text = calloc(size + 1, 1);
  if (text && fread(text, 1, size, file) != (size_t)size) {
    free(text);
    text = NULL;
  }
  fclose(file);
  return text;
}

static struct wlr_render_pass* background_pass;

static struct wlr_scene_rect*
rectangle(struct wlr_scene_tree* tree, int x, int y, int w, int h, float r, float g, float b, float a) {
  const float color[4] = {r * a, g * a, b * a, a};
  if (background_pass) {
    wlr_render_pass_add_rect(
        background_pass,
        &(struct wlr_render_rect_options){
            .box = {x, y, w, h},
            .color = {color[0], color[1], color[2], color[3]},
            .blend_mode = WLR_RENDER_BLEND_MODE_NONE
        }
    );
    return NULL;
  }
  struct wlr_scene_rect* rect = wlr_scene_rect_create(tree, w, h, color);
  wlr_scene_node_set_position(&rect->node, x, y);
  return rect;
}

static int compare_double(const void* a, const void* b) {
  double x = *(const double*)a, y = *(const double*)b;
  return (x > y) - (x < y);
}

#include "glass_gaussian.h"

int main(int argc, char** argv) {
  if (argc < 8) {
    return 2;
  }
  wlr_log_init(WLR_ERROR, NULL);
  int ww = atoi(argv[2]), wh = atoi(argv[3]);
  float scale = atof(argv[4]);
  int transform = atoi(argv[5]), pattern = atoi(argv[6]);
  int frames = argc > 8 ? atoi(argv[8]) : 60;
  if (ww < 32
      || ww > 8192
      || wh < 32
      || wh > 8192
      || !isfinite(scale)
      || scale < 0.5
      || scale > 3
      || frames < 1
      || frames > 1000
      || transform < 0
      || transform > 7
      || pattern < 0
      || pattern > 3) {
    return 2;
  }
  int lw = ww + 256, lh = wh + 256;
  const char* output_size = getenv("UMBRIEL_GLASS_OUTPUT");
  if (output_size && (sscanf(output_size, "%dx%d", &lw, &lh) != 2 || lw < ww + 128 || lh < wh + 128)) {
    return 2;
  }
  int width = (int)ceilf(lw * scale), height = (int)ceilf(lh * scale);
  if (transform & 1) {
    int tmp = width;
    width = height;
    height = tmp;
  }
  struct fixture f;
  if (!fixture_init(&f)) {
    fixture_finish(&f);
    return 77;
  }
  struct fx_renderer* renderer = fx_get_renderer(f.renderer);
  struct wlr_egl_context previous;
  if (!wlr_egl_make_current(renderer->egl, &previous)) {
    return 1;
  }
  fprintf(stderr, "GPU: %s; GL: %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
  if (!renderer->exts.EXT_disjoint_timer_query) {
    return 77;
  }
  GLuint queries[2];
  renderer->procs.glGenQueriesEXT(2, queries);
  struct wlr_output_state setup;
  wlr_output_state_init(&setup);
  wlr_output_state_set_enabled(&setup, true);
  wlr_output_state_set_custom_mode(&setup, width, height, 60000);
  wlr_output_state_set_scale(&setup, scale);
  wlr_output_state_set_transform(&setup, transform);
  if (!wlr_output_commit_state(f.output, &setup)) {
    return 1;
  }
  wlr_output_state_finish(&setup);
  struct wlr_scene* scene = wlr_scene_create();
  struct wlr_scene_output* output = wlr_scene_output_create(scene, f.output);
  wlr_scene_output_set_effect_capture_policy(output, true);
  struct wlr_buffer* background = create_output_buffer(&f, DRM_FORMAT_ARGB8888, lw, lh);
  background_pass = wlr_renderer_begin_buffer_pass(f.renderer, background, NULL);
  if (!background_pass) {
    return 1;
  }
  if (pattern == 0) {
    rectangle(&scene->tree, 0, 0, lw, lh, 0.07, 0.11, 0.2, 1);
    rectangle(&scene->tree, 128 + ww / 2, 0, lw, lh, 0.9, 0.48, 0.25, 1);
    rectangle(&scene->tree, 0, 128 + wh / 2, 128 + ww / 2, lh, 0.1, 0.7, 0.5, 1);
  } else if (pattern == 1) {
    for (int x = 0; x < lw; x++) {
      float t = (float)x / (lw - 1);
      rectangle(&scene->tree, x, 0, 1, lh, 0.06 + 0.7 * t, 0.16 + 0.5 * t, 0.4 + 0.3 * t, 1);
    }
  } else if (pattern == 3) {
    // A diagonal crossing the top/bottom bevel reveals normal displacement;
    // an axis-aligned boundary parallel to that displacement cannot show it.
    rectangle(&scene->tree, 0, 0, lw, lh, 0.17, 0.09, 0.35, 1);
    for (int y = 0; y < lh; y++) {
      int edge = 128 + ww / 2 + (y - 128) * 0.4;
      rectangle(&scene->tree, 0, y, edge, 1, 0.8, 0.36, 0.65, 1);
      rectangle(&scene->tree, edge + 100, y, 18, 1, 0.8, 0.85, 1.0, 1);
    }
  } else {
    rectangle(&scene->tree, 0, 0, lw, lh, 0.025, 0.035, 0.06, 1);
    for (int x = 25; x < lw; x += 53) {
      rectangle(&scene->tree, x, 0, 1, lh, 1, 1, 1, 1);
    }
    for (int y = 35; y < lh; y += 71) {
      rectangle(&scene->tree, 0, y, lw, 1, 1, 0.85, 0.6, 1);
    }
  }
  if (!wlr_render_pass_submit(background_pass)) {
    return 1;
  }
  background_pass = NULL;
  if (getenv("UMBRIEL_GLASS_GAUSSIAN")) {
    struct wlr_texture* input = wlr_texture_from_buffer(f.renderer, background);
    if (!input
        || !gaussian_comparison(renderer, input, argv[7], 1, ww, wh)
        || !gaussian_comparison(renderer, input, argv[7], 2, ww, wh)) {
      return 1;
    }
    wlr_texture_destroy(input);
  }
  wlr_scene_buffer_create(&scene->tree, background);
  wlr_buffer_drop(background);
  // Bright boundary immediately outside the left edge catches window-local clamping.
  struct wlr_scene_rect* marker = rectangle(&scene->tree, 119, 128, 5, wh, 1, 0.9, 0.3, 1);
  struct wlr_scene_tree* window = wlr_scene_tree_create(&scene->tree);
  wlr_scene_node_set_position(&window->node, 128, 128);
  struct wlr_scene_blur* blur = wlr_scene_blur_create(window, ww, wh);
  wlr_scene_blur_set_corner_radius(blur, 10);
  wlr_scene_blur_set_should_only_blur_bottom_layer(blur, false);
  wlr_scene_set_blur_data(scene, 3, 5 * scale, 0, 1, 1, 1);
  struct fx_effect_shader* shader = NULL;
  if (strcmp(argv[1], "-") != 0) {
    char* source = read_shader(argv[1]);
    if (source == NULL) {
      fprintf(stderr, "cannot read shader: %s\n", argv[1]);
      return 1;
    }
    shader = fx_effect_shader_create(f.renderer, FX_EFFECT_BACKDROP, source, argv[1]);
    free(source);
    if (!shader) {
      return 1;
    }
    const char* tail_path = getenv("UMBRIEL_MATERIAL_TAIL");
    const char* pass_count = getenv("UMBRIEL_MATERIAL_PASSES");
    int count = pass_count != NULL ? atoi(pass_count) : (tail_path != NULL ? 2 : 1);
    if (count < 1 || count > FX_MATERIAL_MAX_PASSES) {
      return 2;
    }
    struct fx_effect_shader* tails[FX_MATERIAL_MAX_PASSES - 1] = {0};
    for (int i = 0; i < count - 1; ++i) {
      char* source = tail_path != NULL ? read_shader(tail_path) : NULL;
      if (tail_path != NULL && source == NULL) {
        return 1;
      }
      tails[i] = fx_effect_shader_create(
          f.renderer, FX_EFFECT_BACKDROP,
          source != NULL ? source : "vec4 backdrop(vec2 uv) { return umbriel_sample(uv); }", "benchmark-tail"
      );
      free(source);
      if (tails[i] == NULL) {
        return 1;
      }
    }
    if (!fx_effect_shader_set_passes(shader, tails, count - 1)) {
      return 1;
    }
    for (int i = 0; i < count - 1; ++i) {
      fx_effect_shader_unref(tails[i]);
    }
    if (getenv("UMBRIEL_GLASS_INPUT")) {
      const char* padding = getenv("UMBRIEL_GLASS_PADDING");
      fx_effect_shader_set_backdrop_input(shader, 5, 3, padding ? atoi(padding) : 32);
    }
    const struct fx_animation_parameters params = {0};
    wlr_scene_node_set_animation(&blur->node, FX_SLOT_WINDOW, shader, &params);
  }
  // Same alpha as Foot; fine opaque strokes are composited after the backdrop.
  struct wlr_scene_rect* client = rectangle(window, 0, 0, ww, wh, 0.04, 0.04, 0.05, 0.05);
  for (int y = 45; y < 100; y += 14) {
    for (int x = 40; x < 220; x += 9) {
      rectangle(window, x, y, 1, 8, 0.95, 0.95, 0.95, 1);
      rectangle(window, x, y + 7, 5, 1, 0.95, 0.95, 0.95, 1);
    }
  }
  const struct wlr_drm_format* format = get_render_format(&f, DRM_FORMAT_ARGB8888);
  struct wlr_swapchain* swapchain = wlr_swapchain_create(f.allocator, width, height, format);
  double times[1000];
  const bool verify = getenv("UMBRIEL_GLASS_VERIFY") != NULL;
  uint8_t* incremental = verify ? malloc((size_t)width * height * 4) : NULL;
  uint8_t* reference = verify ? calloc((size_t)width * height, 4) : NULL;
  uint8_t* pixels = malloc((size_t)width * height * 4);
  bool ok = swapchain && pixels;
  for (int frame = -10; ok && frame < frames; frame++) {
    // Alternate incremental updates with a forced-full reference of the same
    // state. Exercise motion, resizing, an outer capture, and support-only damage.
    if (verify && frame >= 0 && frame % 2 == 0) {
      const int phase = (frame / 2) % 4;
      if (phase == 0) {
        wlr_scene_node_set_position(&window->node, 128 + (frame % 13), 128 + (frame % 7));
        wlr_scene_blur_set_size(blur, ww - (frame % 17), wh - (frame % 11));
        wlr_scene_rect_set_size(client, ww - (frame % 17), wh - (frame % 11));
      }
      if (phase == 1) {
        float color[4] = {0.1F + (frame % 7) * 0.1F, 0.2F, 0.8F, 1};
        wlr_scene_rect_set_color(marker, color);
      }
      if (phase == 2) {
        struct fx_effect_shader* identity = fx_effect_shader_create(
            f.renderer, FX_EFFECT_ANIMATION, "vec4 animation(vec2 uv) { return umbriel_sample(uv); }", "glass-capture"
        );
        const struct fx_animation_parameters params = {0};
        wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOWS_MOVE, identity, &params);
        fx_effect_shader_unref(identity);
      }
      if (phase == 3) {
        wlr_scene_node_set_animation(&window->node, FX_SLOT_WINDOWS_MOVE, NULL, NULL);
      }
    } else {
      wlr_scene_output_damage_whole_for_test(output);
    }
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    struct wlr_scene_output_state_options options = {.swapchain = swapchain};
    glFinish();
    GLint disjoint = GL_FALSE;
    glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
    renderer->procs.glQueryCounterEXT(queries[0], GL_TIMESTAMP_EXT);
    ok = wlr_scene_output_build_state(output, &state, &options) && state.buffer;
    renderer->procs.glQueryCounterEXT(queries[1], GL_TIMESTAMP_EXT);
    glFinish();
    GLuint64 start, end;
    renderer->procs.glGetQueryObjectui64vEXT(queries[0], GL_QUERY_RESULT_EXT, &start);
    renderer->procs.glGetQueryObjectui64vEXT(queries[1], GL_QUERY_RESULT_EXT, &end);
    glGetIntegerv(GL_GPU_DISJOINT_EXT, &disjoint);
    if (disjoint) {
      ok = false;
    }
    if (frame >= 0) {
      times[frame] = (end - start) / 1e6;
    }
    if (ok && verify && frame >= 0) {
      ok = read_buffer(&f, state.buffer, DRM_FORMAT_ARGB8888, width * 4, pixels);
      if (frame % 8 == 4 || frame % 8 == 6) {
        int changed = 0, maximum = 0;
        for (int i = 0; i < width * height * 4; i++) {
          int difference = abs((int)pixels[i] - reference[i]);
          if (difference > 2) {
            if (changed < 8) {
              fprintf(
                  stderr, "capture pixel (%d,%d) channel %d: %d -> %d\n", (i / 4) % width, (i / 4) / width, i % 4,
                  reference[i], pixels[i]
              );
            }
            changed++;
          }
          if (difference > maximum) {
            maximum = difference;
          }
        }
        if (changed) {
          fprintf(stderr, "identity capture changed glass: frame=%d channels=%d maximum=%d\n", frame, changed, maximum);
          ok = false;
        }
      }
      memcpy(reference, pixels, (size_t)width * height * 4);
      if (frame % 2 == 0) {
        memcpy(incremental, pixels, (size_t)width * height * 4);
      } else {
        int changed = 0, maximum = 0;
        for (int i = 0; i < width * height * 4; i++) {
          int difference = abs((int)pixels[i] - incremental[i]);
          if (difference > 1) {
            changed++;
          }
          if (difference > maximum) {
            maximum = difference;
          }
        }
        if (changed) {
          fprintf(stderr, "incremental/full mismatch: frame=%d channels=%d maximum=%d\n", frame, changed, maximum);
          ok = false;
        }
      }
    }
    if (ok && frame == frames - 1) {
      ok = read_buffer(&f, state.buffer, DRM_FORMAT_ARGB8888, width * 4, pixels);
    }
    wlr_scene_output_acknowledge_damage_for_test(output, &state);
    pixman_region32_clear(&output->pending_commit_damage);
    wlr_output_state_finish(&state);
  }
  if (ok) {
    FILE* capture = fopen(argv[7], "wb");
    if (!capture) {
      return 1;
    }
    fprintf(capture, "P6\n%d %d\n255\n", width, height);
    for (int i = 0; i < width * height; i++) {
      uint8_t rgb[3] = {pixels[4 * i + 2], pixels[4 * i + 1], pixels[4 * i]};
      fwrite(rgb, 1, 3, capture);
    }
    fclose(capture);
    qsort(times, frames, sizeof(*times), compare_double);
    struct fx_renderer_stats stats = fx_renderer_get_stats(f.renderer);
    printf(
        "%s,%d,%d,%.2f,%d,%d,%.6f,%.6f,%llu,%llu\n", argv[1], ww, wh, scale, transform, pattern, times[frames / 2],
        times[(frames - 1) * 95 / 100], (unsigned long long)stats.live_scratch_bytes,
        (unsigned long long)stats.live_cache_bytes
    );
  }
  free(reference);
  free(incremental);
  free(pixels);
  wlr_swapchain_destroy(swapchain);
  fx_effect_shader_unref(shader);
  wlr_scene_node_destroy(&scene->tree.node);
  renderer->procs.glDeleteQueriesEXT(2, queries);
  wlr_egl_restore_context(&previous);
  fixture_finish(&f);
  return ok ? 0 : 1;
}
