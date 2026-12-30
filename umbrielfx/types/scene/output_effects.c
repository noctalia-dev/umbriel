#include "types/scene/output_effects.h"

#include "render/fx_renderer/fx_renderer.h"
#include "types/scene/effect_damage.h"
#include "types/scene/effects.h"
#include "types/wlr_scene.h"
#include "umbrielfx/render/pass.h"
#include "umbrielfx/types/wlr_scene.h"

#include <math.h>
#include <pixman.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/util/log.h>

// Drops the effect captures this scene output saved into its swapchain buffers.
void output_effects_release_capture(struct wlr_scene_output* scene_output) {
  struct wlr_renderer* renderer = scene_output->output->renderer;
  if (renderer == NULL || !wlr_renderer_is_fx(renderer)) {
    return;
  }
  struct fx_renderer* fx_renderer = fx_get_renderer(renderer);
  // Dropping a capture removes its framebuffer from this list: rescan after each.
  bool released;
  do {
    released = false;
    struct fx_framebuffer* buffer;
    wl_list_for_each(buffer, &fx_renderer->buffers, link) {
      if (buffer->effect_capture_owner == scene_output) {
        fx_framebuffer_release_effect_capture(buffer);
        released = true;
        break;
      }
    }
  } while (released);
}

static void scene_output_effects_destroy(struct wlr_addon* addon) {
  struct scene_output_effects* effects = wl_container_of(addon, effects, addon);
  output_effects_release_capture(effects->output);
  effects->output->output_effects_configured = false;
  fx_effect_shader_unref(effects->screen);
  fx_effect_shader_unref(effects->cursor);
  fx_effect_shader_unref(effects->zoom);
  fx_animation_history_finish(&effects->screen_history);
  fx_animation_history_finish(&effects->cursor_history);
  fx_animation_history_finish(&effects->zoom_history);
  wl_list_remove(&effects->destroy.link);
  wlr_addon_finish(addon);
  free(effects);
}

static const struct wlr_addon_interface scene_output_effects_impl = {
    .name = "scene_output_effects",
    .destroy = scene_output_effects_destroy,
};

static void scene_output_effects_handle_destroy(struct wl_listener* listener, void* data) {
  struct scene_output_effects* effects = wl_container_of(listener, effects, destroy);
  scene_output_effects_destroy(&effects->addon);
}

struct scene_output_effects* scene_output_effects_get(struct wlr_scene_output* output, bool create) {
  struct wlr_addon* addon = wlr_addon_find(&output->output->addons, output, &scene_output_effects_impl);
  if (addon != NULL) {
    struct scene_output_effects* effects = wl_container_of(addon, effects, addon);
    return effects;
  }
  if (!create) {
    return NULL;
  }
  struct scene_output_effects* effects = calloc(1, sizeof(*effects));
  if (effects == NULL) {
    return NULL;
  }
  effects->output = output;
  fx_animation_history_init(&effects->screen_history);
  fx_animation_history_init(&effects->cursor_history);
  fx_animation_history_init(&effects->zoom_history);
  wlr_addon_init(&effects->addon, &output->output->addons, output, &scene_output_effects_impl);
  effects->destroy.notify = scene_output_effects_handle_destroy;
  wl_signal_add(&output->events.destroy, &effects->destroy);
  return effects;
}

static bool effect_reads_audio(struct fx_effect_shader* shader) {
  return fx_effect_shader_reads(shader, "umbriel_audio_bands") || fx_effect_shader_reads(shader, "umbriel_audio_ready");
}

bool wlr_scene_output_audio_active(struct wlr_scene_output* output) {
  if (!output->output->enabled) {
    return false;
  }
  struct scene_output_effects* out = scene_output_effects_get(output, false);
  if (out != NULL && (effect_reads_audio(out->screen) || (out->pointer_visible && effect_reads_audio(out->cursor)))) {
    return true;
  }
  struct scene_effects* effects = scene_effects_get(output->scene, false);
  if (effects == NULL) {
    return false;
  }
  struct wlr_box box = {.x = output->x, .y = output->y};
  wlr_output_effective_resolution(output->output, &box.width, &box.height);
  struct scene_animation* animation;
  wl_list_for_each(animation, &effects->animations, link) {
    for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
      if (effect_reads_audio(animation->shaders[slot]) && wlr_scene_node_visible_in_box(animation->node, &box)) {
        return true;
      }
    }
  }
  return false;
}

void wlr_scene_output_set_effect_audio(struct wlr_scene_output* output, const float audio[FX_AUDIO_VALUES]) {
  struct scene_output_effects* effects = scene_output_effects_get(output, audio[FX_AUDIO_BANDS] != 0);
  if (effects == NULL || memcmp(effects->audio, audio, sizeof(effects->audio)) == 0) {
    return;
  }
  memcpy(effects->audio, audio, sizeof(effects->audio));
  if (wlr_scene_output_audio_active(output)) {
    scene_output_damage_whole(output);
  }
}

// Drops the capture-role feedback history of every effect on `output` only.
void scene_reset_capture_histories(struct wlr_scene* scene, struct wlr_output* output) {
  struct wlr_scene_output* scene_output = wlr_scene_get_scene_output(scene, output);
  struct scene_output_effects* output_effects =
      scene_output != NULL ? scene_output_effects_get(scene_output, false) : NULL;
  if (output_effects != NULL) {
    fx_animation_history_reset_role(&output_effects->screen_history, output, 1);
    fx_animation_history_reset_role(&output_effects->cursor_history, output, 1);
  }
  struct scene_effects* effects = scene_effects_get(scene, false);
  if (effects == NULL) {
    return;
  }
  struct scene_animation* animation;
  wl_list_for_each(animation, &effects->animations, link) {
    if (animation->light != NULL) {
      fx_effect_light_cache_destroy(animation->light->capture_cache);
      animation->light->capture_cache = NULL;
    }
    for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
      fx_animation_history_reset_role(&animation->histories[slot], output, 1);
    }
  }
}

void wlr_scene_output_set_effect_capture_policy(struct wlr_scene_output* output, bool in_capture) {
  // The default (false) needs no state, so only true creates the addon.
  struct scene_output_effects* effects = scene_output_effects_get(output, in_capture);
  if (effects == NULL || effects->in_capture == in_capture) {
    return;
  }
  effects->in_capture = in_capture;
  scene_reset_capture_histories(output->scene, output->output);
  output_effects_release_capture(output);
  scene_output_damage_whole(output);
}

// The cursor effect's square in output-local logical coordinates on an output
// `width` x `height` logical px.
struct wlr_box output_effects_cursor_box(const struct scene_output_effects* effects, int width, int height) {
  const struct wlr_scene_output* output = effects->output;
  if (effects->cursor_radius <= 0) {
    return (struct wlr_box){.width = width, .height = height};
  }
  const int r = effects->cursor_radius;
  struct wlr_box box = {
      .x = (int)floor(effects->pointer_x - output->x) - r,
      .y = (int)floor(effects->pointer_y - output->y) - r,
      .width = 2 * r + 1,
      .height = 2 * r + 1,
  };
  for (unsigned i = 0; i < effects->motion_count; ++i) {
    const int x = (int)floor(effects->motion[i].x - output->x) - r;
    const int y = (int)floor(effects->motion[i].y - output->y) - r;
    const int right = box.x + box.width > x + 2 * r + 1 ? box.x + box.width : x + 2 * r + 1;
    const int bottom = box.y + box.height > y + 2 * r + 1 ? box.y + box.height : y + 2 * r + 1;
    box.x = x < box.x ? x : box.x;
    box.y = y < box.y ? y : box.y;
    box.width = right - box.x;
    box.height = bottom - box.y;
  }
  return box;
}

static void output_effects_damage_cursor(struct scene_output_effects* effects) {
  if (effects->cursor == NULL || !effects->pointer_visible) {
    return;
  }
  struct wlr_scene_output* output = effects->output;
  int width, height;
  wlr_output_effective_resolution(output->output, &width, &height);
  const struct wlr_box box = output_effects_cursor_box(effects, width, height);
  pixman_region32_t damage;
  pixman_region32_init_rect(&damage, box.x, box.y, box.width, box.height);
  scale_region(&damage, output->output->scale, true);
  output_to_buffer_coords(&damage, output->output);
  scene_output_damage(output, &damage);
  pixman_region32_fini(&damage);
}

bool wlr_scene_output_cursor_motion_active(struct wlr_scene_output* output) {
  struct scene_output_effects* effects = scene_output_effects_get(output, false);
  return effects != NULL && effects->pointer_visible && effects->motion_count > 0;
}

void wlr_scene_output_set_effect_time(struct wlr_scene_output* output, uint64_t msec) {
  struct scene_output_effects* effects = scene_output_effects_get(output, false);
  if (effects == NULL || effects->motion_time == msec) {
    return;
  }
  if (effects->motion_count > 0) {
    output_effects_damage_cursor(effects);
  }
  const unsigned lifetime = fx_effect_shader_reads(effects->cursor, "umbriel_pointer_path") ? 2000u : 300u;
  unsigned expired = 0;
  while (expired < effects->motion_count
         && (msec < effects->motion[expired].time || msec - effects->motion[expired].time >= lifetime)) {
    ++expired;
  }
  effects->motion_count -= expired;
  memmove(effects->motion, effects->motion + expired, effects->motion_count * sizeof(effects->motion[0]));
  effects->motion_time = msec;
}

static void output_effects_update_configured(struct scene_output_effects* effects) {
  effects->output->output_effects_configured =
      effects->screen != NULL || effects->cursor != NULL || effects->zoom_factor > 1.0;
}

static const struct fx_animation_parameters output_effects_no_parameters = {0};

void wlr_scene_output_set_screen_effect(
    struct wlr_scene_output* output, struct fx_effect_shader* shader, const struct fx_animation_parameters* parameters
) {
  struct scene_output_effects* effects = scene_output_effects_get(output, shader != NULL);
  if (effects == NULL) {
    return;
  }
  if (parameters == NULL) {
    parameters = &output_effects_no_parameters;
  }
  if (effects->screen == shader && (shader == NULL || parameters_equal(parameters, &effects->screen_parameters))) {
    return;
  }
  if (effects->screen != shader) {
    fx_animation_history_reset(&effects->screen_history);
  }
  fx_effect_shader_unref(effects->screen);
  effects->screen = fx_effect_shader_ref(shader);
  effects->screen_parameters = *parameters;
  output_effects_update_configured(effects);
  scene_output_damage_whole(output);
}

void wlr_scene_output_set_cursor_effect(
    struct wlr_scene_output* output, struct fx_effect_shader* shader, const struct fx_animation_parameters* parameters,
    int radius
) {
  struct scene_output_effects* effects = scene_output_effects_get(output, shader != NULL);
  if (effects == NULL) {
    return;
  }
  if (parameters == NULL) {
    parameters = &output_effects_no_parameters;
  }
  if (effects->cursor == shader
      && effects->cursor_radius == radius
      && (shader == NULL || parameters_equal(parameters, &effects->cursor_parameters))) {
    return;
  }
  output_effects_damage_cursor(effects);
  // Pointer updates are dropped without a program, so a new one waits for the next push.
  if (effects->cursor != shader) {
    fx_animation_history_reset(&effects->cursor_history);
    effects->pointer_visible = false;
    effects->motion_count = 0;
  }
  fx_effect_shader_unref(effects->cursor);
  effects->cursor = fx_effect_shader_ref(shader);
  effects->cursor_radius = radius;
  effects->cursor_parameters = *parameters;
  output_effects_update_configured(effects);
  output_effects_damage_cursor(effects);
}

static const char output_zoom_source[] =
    "uniform vec3 umbriel_zoom;\n"
    "vec4 screen(vec2 uv) { return umbriel_sample(umbriel_zoom.xy + (uv - umbriel_zoom.xy) / umbriel_zoom.z); }\n";

// Compiles the zoom program for `renderer` unless it already belongs to it: a recovered renderer replaces the one the
// program was linked on.
static bool output_zoom_program(struct scene_output_effects* effects, struct wlr_renderer* renderer) {
  if (effects->zoom != NULL && effects->zoom->renderer == fx_get_renderer(renderer)) {
    return true;
  }
  fx_effect_shader_unref(effects->zoom);
  fx_animation_history_reset(&effects->zoom_history);
  effects->zoom = fx_effect_shader_create(renderer, FX_EFFECT_SCREEN, output_zoom_source, "output zoom");
  return effects->zoom != NULL;
}

void wlr_scene_output_set_zoom(struct wlr_scene_output* output, double factor, double u, double v) {
  const bool active = factor > 1.0;
  struct scene_output_effects* effects = scene_output_effects_get(output, active);
  if (effects == NULL) {
    return;
  }
  if (!active) {
    factor = 0.0;
  }
  if (effects->zoom_factor == factor && (!active || (effects->zoom_u == u && effects->zoom_v == v))) {
    return;
  }
  if (active && !output_zoom_program(effects, output->output->renderer)) {
    wlr_log(WLR_ERROR, "Cannot compile the output zoom program; the output stays unzoomed");
    return;
  }
  effects->zoom_factor = factor;
  effects->zoom_u = u;
  effects->zoom_v = v;
  output_effects_update_configured(effects);
  scene_output_damage_whole(output);
}

void wlr_scene_output_set_effect_pointer(struct wlr_scene_output* output, double lx, double ly, bool visible) {
  if (!output->output_effects_configured) {
    return;
  }
  struct scene_output_effects* effects = scene_output_effects_get(output, false);
  if (effects == NULL || effects->cursor == NULL) {
    return;
  }
  int width, height;
  wlr_output_effective_resolution(output->output, &width, &height);
  const bool inside = lx >= output->x && ly >= output->y && lx < output->x + width && ly < output->y + height;
  const bool shown = visible && inside;
  if (effects->pointer_visible == shown && effects->pointer_x == lx && effects->pointer_y == ly) {
    return;
  }
  output_effects_damage_cursor(effects);
  if (effects->pointer_visible && !shown) {
    fx_animation_history_reset(&effects->cursor_history);
  }
  if (!shown) {
    effects->motion_count = 0;
  } else if (
      (fx_effect_shader_reads(effects->cursor, "umbriel_pointer_history")
       || fx_effect_shader_reads(effects->cursor, "umbriel_pointer_path"))
      && (!effects->pointer_visible || effects->pointer_x != lx || effects->pointer_y != ly)
  ) {
    // Keep the newest event while spacing older samples by about one 30 Hz frame.
    unsigned count = effects->motion_count;
    if (count >= 2 && effects->motion_time - effects->motion[count - 2].time < 32) {
      --count;
    }
    const unsigned capacity = fx_effect_shader_reads(effects->cursor, "umbriel_pointer_path") ? 64 : 8;
    if (count == capacity) {
      memmove(effects->motion, effects->motion + 1, (capacity - 1) * sizeof(effects->motion[0]));
      --count;
    }
    effects->motion[count].x = lx;
    effects->motion[count].y = ly;
    effects->motion[count].time = effects->motion_time;
    effects->motion_count = count + 1;
  }
  effects->pointer_x = lx;
  effects->pointer_y = ly;
  effects->pointer_visible = shown;
  output_effects_damage_cursor(effects);
}

bool output_effects_active(const struct scene_output_effects* effects) {
  return effects != NULL
      && (effects->screen != NULL
          || effects->zoom_factor > 1.0
          || (effects->cursor != NULL && effects->pointer_visible));
}

bool scene_entries_classify_effects(
    struct render_data* data, const struct scene_output_effects* output_effects, bool capture_pending
) {
  const bool persistent_effects = data->effects != NULL && data->effects->persistent > 0;
  const bool bounded_effects = data->effects != NULL && data->effects->bounded > 0;
  bool in_place_visible = false;
  data->persistent_visible = false;
  if (persistent_effects) {
    for (int i = 0; i < data->entry_count; i++) {
      struct scene_animation* animation = effect_over_node(data->entries[i].node);
      if (animation == NULL || !animation->persistent) {
        continue;
      }
      data->persistent_visible = true;
      in_place_visible = animation->in_place;
      if (in_place_visible || !capture_pending) {
        break;
      }
    }
  }
  if (output_effects_active(output_effects)) {
    data->persistent_visible = true;
    in_place_visible = true;
  }
  if (bounded_effects && !data->transient_effects) {
    for (int i = 0; i < data->entry_count; i++) {
      const struct scene_animation* animation = effect_over_node(data->entries[i].node);
      if (animation != NULL && animation->bounded) {
        data->transient_effects = true;
        break;
      }
    }
  }
  return in_place_visible;
}

// Runs one output slot in place over `logical_box` of what the target holds.
// Nothing runs when the damage misses the box, so feedback history carries over.
static void render_output_effect(
    struct fx_effect_shader* shader, const struct fx_animation_parameters* parameters,
    struct fx_animation_history* history, const struct wlr_box* logical_box, const float* pointer,
    const struct fx_cursor_path* pointer_path, const struct render_data* data
) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  if (shader == NULL || shader->renderer != pass->buffer->renderer) {
    return;
  }
  struct wlr_box box = *logical_box;
  transform_output_box(&box, data);
  if (!region_touches_box(&data->damage, &box)) {
    return;
  }
  const struct fx_effect_composite composite = {
      .shader = shader,
      .parameters = parameters,
      .audio = data->audio,
      .box = box,
      .logical_box = *logical_box,
      .transform = data->transform,
      .capture_clip = &data->damage,
      .output_clip = &data->damage,
      .history = history,
      .output = data->output->output,
      .update_history = true,
      .role = data->effect_capture ? 1 : 0,
      .pointer = pointer,
      .pointer_path = pointer_path,
  };
  fx_render_pass_effect_in_place(pass, &composite);
}

// The screen slot, then the cursor slot over its result.
void render_output_effects(struct scene_output_effects* effects, const struct render_data* data) {
  if (effects == NULL || (data->effect_capture && !data->include_capture_effects)) {
    return;
  }
  const struct wlr_box whole = {.width = data->logical.width, .height = data->logical.height};
  render_output_effect(
      effects->screen, &effects->screen_parameters, &effects->screen_history, &whole, NULL, NULL, data
  );
  if (effects->cursor == NULL || !effects->pointer_visible) {
    return;
  }
  const struct wlr_box box = output_effects_cursor_box(effects, data->logical.width, data->logical.height);
  const float pointer[2] = {
      box.width > 0 ? (float)((effects->pointer_x - effects->output->x - box.x) / box.width) : 0,
      box.height > 0 ? (float)((effects->pointer_y - effects->output->y - box.y) / box.height) : 0,
  };
  struct fx_animation_parameters parameters = effects->cursor_parameters;
  struct fx_uniform* count = fx_parameters_add_uniform(&parameters, "umbriel_pointer_count", FX_UNIFORM_INT, 1);
  struct fx_uniform* history = fx_parameters_add_uniform(&parameters, "umbriel_pointer_history", FX_UNIFORM_VEC4, 8);
  struct fx_cursor_path path = {.count = effects->motion_count};
  if (count != NULL && history != NULL) {
    count->ints[0] = effects->motion_count;
    for (unsigned i = 0; i < effects->motion_count; ++i) {
      path.points[i][0] = (effects->motion[i].x - effects->output->x - box.x) / box.width;
      path.points[i][1] = (effects->motion[i].y - effects->output->y - box.y) / box.height;
      path.points[i][2] = (effects->motion_time - effects->motion[i].time) / 1000.0f;
      path.points[i][3] = (effects->motion[i].time % 60000) / 1000.0f;
      if (i < 8) {
        memcpy(history->floats + 4 * i, path.points[i], 4 * sizeof(float));
      }
    }
  }
  render_output_effect(effects->cursor, &parameters, &effects->cursor_history, &box, pointer, &path, data);
}

void render_output_zoom(struct scene_output_effects* effects, const struct render_data* data) {
  if (effects == NULL || effects->zoom_factor <= 1.0 || (data->effect_capture && !data->include_capture_effects)) {
    return;
  }
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  if (!output_zoom_program(effects, &pass->buffer->renderer->wlr_renderer)) {
    return;
  }
  const struct wlr_box whole = {.width = data->logical.width, .height = data->logical.height};
  struct fx_animation_parameters parameters = {0};
  struct fx_uniform* zoom = fx_parameters_add_uniform(&parameters, "umbriel_zoom", FX_UNIFORM_VEC3, 1);
  if (zoom == NULL || whole.width <= 0 || whole.height <= 0) {
    return;
  }
  zoom->floats[0] = (float)effects->zoom_u;
  zoom->floats[1] = (float)effects->zoom_v;
  zoom->floats[2] = (float)effects->zoom_factor;
  render_output_effect(effects->zoom, &parameters, &effects->zoom_history, &whole, NULL, NULL, data);
}
