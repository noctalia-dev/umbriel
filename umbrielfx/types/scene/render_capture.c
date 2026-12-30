#include "types/scene/render_capture.h"

#include "render/fx_renderer/effect.h"
#include "render/fx_renderer/fx_renderer.h"
#include "types/scene/background.h"
#include "types/scene/blur_damage.h"
#include "types/scene/effects.h"
#include "types/scene/output_effects.h"
#include "types/scene/presentation.h"
#include "types/scene/workspace_render.h"
#include "types/wlr_scene.h"
#include "umbrielfx/render/pass.h"
#include "umbrielfx/types/scene_capture.h"
#include "umbrielfx/types/wlr_scene.h"

#include <drm_fourcc.h>
#include <math.h>
#include <pixman.h>
#include <string.h>
#include <wlr/render/allocator.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/util/transform.h>

struct capture_list {
  struct wl_array entries;
  struct wl_array regions;
  struct wlr_box box;
  bool failed;
};

bool umbrielfx_scene_buffer_captured(struct wlr_scene_buffer* buffer, struct wlr_scene_output* output) {
  return output->capture_exclusion_active && (buffer->capture_outputs & (UINT64_C(1) << output->index)) != 0;
}

void reset_capture_outputs(struct wlr_scene_node* node, struct wlr_scene_output* output) {
  if (node->type == WLR_SCENE_NODE_BUFFER) {
    wlr_scene_buffer_from_node(node)->capture_outputs &= ~(UINT64_C(1) << output->index);
  } else if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_node* child;
    wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) { reset_capture_outputs(child, output); }
  }
}

// Draw every eligible node in stacking order. This deliberately
// trades capture overdraw for visibility independent of display occlusion.
static bool
capture_list_iterator(struct wlr_scene_node* node, int lx, int ly, const pixman_region32_t* clip, void* data) {
  struct capture_list* list = data;
  if (scene_node_invisible(node) || umbrielfx_scene_node_capture_excluded(node)) {
    return false;
  }
  int width, height;
  scene_node_get_size(node, &width, &height);
  pixman_region32_t visible;
  pixman_region32_init_rect(&visible, lx, ly, width, height);
  scene_presentation_region(node, &visible, true);
  bool ok =
      pixman_region32_intersect_rect(&visible, &visible, list->box.x, list->box.y, list->box.width, list->box.height);
  if (clip != NULL) {
    ok = pixman_region32_intersect(&visible, &visible, clip) && ok;
  }
  if (!ok || pixman_region32_empty(&visible)) {
    pixman_region32_fini(&visible);
    list->failed |= !ok;
    return !ok;
  }
  struct render_list_entry* entry = wl_array_add(&list->entries, sizeof(*entry));
  if (entry == NULL) {
    pixman_region32_fini(&visible);
    list->failed = true;
    return true;
  }
  pixman_region32_t* slot = wl_array_add(&list->regions, sizeof(*slot));
  if (slot == NULL) {
    list->entries.size -= sizeof(*entry);
    pixman_region32_fini(&visible);
    list->failed = true;
    return true;
  }
  *slot = visible;
  *entry = (struct render_list_entry){.node = node, .x = lx, .y = ly, .capture_visible = NULL};
  return false;
}

static bool render_capture_scene(
    struct wlr_scene_node* root, struct render_data* data, const struct wlr_scene_output_state_options* options
) {
  struct wlr_scene* scene = scene_node_get_root(root);
  struct capture_list list = {.box = data->logical};
  wl_array_init(&list.entries);
  wl_array_init(&list.regions);
  scene_nodes_in_box(root, &list.box, capture_list_iterator, &list);
  struct render_list_entry* entries = list.entries.data;
  pixman_region32_t* regions = list.regions.data;
  const int count = list.entries.size / sizeof(*entries);
  for (int i = 0; i < count; ++i) {
    entries[i].capture_visible = &regions[i];
  }
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  if (!list.failed
      && pass->fx_offscreen_buffers == NULL
      && !fx_render_pass_init_offscreen_buffers(data->render_pass, data->output->output)) {
    list.failed = true;
  }
  if (!list.failed) {
    const bool prev_has_blur = pass->has_blur;
    const bool prev_skip_no_blur = pass->skip_optimized_no_blur;
    const struct scene_blur_usage capture_blur = scene_entries_classify_blur(scene, data->effects, entries, count);
    struct render_data capture = *data;
    capture.entries = entries;
    capture.entry_count = count;
    capture.has_optimized_blur_consumer = capture_blur.has_optimized_consumer;
    pass->has_blur = capture_blur.has_consumer;
    pass->skip_optimized_no_blur = !capture_blur.has_partial_optimized;
    render_workspace_scene(options, &capture);
    pass->has_blur = prev_has_blur;
    pass->skip_optimized_no_blur = prev_skip_no_blur;
    list.failed = pass->animation_failed;
  }
  for (int i = 0; i < count; ++i) {
    pixman_region32_fini(&regions[i]);
  }
  wl_array_release(&list.regions);
  wl_array_release(&list.entries);
  return !list.failed;
}

static bool render_capture_exclusion(struct render_data* data, const struct wlr_scene_output_state_options* options) {
  return render_capture_scene(&data->output->scene->tree.node, data, options);
}

struct capture_composition scene_output_begin_capture(
    struct wlr_scene_output* scene_output, const struct wlr_scene_output_state_options* options, bool in_place_visible,
    struct scene_output_effects** output_effects
) {
  const bool exclusion = options->capture_exclusion;
  const bool pending = options->effect_capture_pending || exclusion;
  struct capture_composition capture = {.failed = exclusion && scene_output->scene->capture_policy_failed};
  capture.unfiltered = !capture.failed
      && (exclusion || (pending && in_place_visible && (*output_effects == NULL || !(*output_effects)->in_capture)));
  if (capture.unfiltered && *output_effects == NULL) {
    *output_effects = scene_output_effects_get(scene_output, true);
    capture.unfiltered = *output_effects != NULL;
    capture.failed |= exclusion && !capture.unfiltered;
  }
  if (*output_effects != NULL) {
    if ((*output_effects)->capture_was_pending && !pending) {
      // The capture ended: its histories and buffers go with it.
      scene_reset_capture_histories(scene_output->scene, scene_output->output);
      output_effects_release_capture(scene_output);
    }
    (*output_effects)->capture_was_pending = pending;
  }
  return capture;
}

bool scene_output_render_compositions(
    const struct wlr_scene_output_state_options* options, struct render_data* data,
    struct scene_output_effects* output_effects, struct capture_composition* capture
) {
  if (!capture->unfiltered) {
    render_workspace_scene(options, data);
    return false;
  }
  struct wlr_scene_output* scene_output = data->output;
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(data->render_pass);
  const struct wlr_buffer* buffer = fx_pass->output_buffer->buffer;
  struct render_data clean = *data;
  clean.effect_capture = true;
  clean.include_capture_effects = options->capture_exclusion && (output_effects == NULL || output_effects->in_capture);
  if (options->capture_exclusion) {
    capture->failed = !render_capture_exclusion(&clean, options);
  } else {
    render_workspace_scene(options, &clean);
  }
  if (!capture->failed) {
    render_output_effects(output_effects, &clean);
    capture->failed = options->capture_exclusion && fx_pass->animation_failed;
  }
  wlr_output_add_software_cursors_to_render_pass(scene_output->output, data->render_pass, &data->damage);
  render_output_zoom(output_effects, &clean);
  if (!capture->failed && fx_render_pass_save_effect_capture(fx_pass)) {
    fx_pass->output_buffer->effect_capture_owner = scene_output;
  } else if (options->capture_exclusion) {
    // A failed capture must not replace the local scene with the filtered
    // composition. Imports of this protected buffer will fail closed.
    capture->failed = true;
    fx_pass->animation_failed = false;
  } else {
    return true;
  }
  // Start the display composition from the background again.
  render_background(data->render_pass, scene_output->scene, buffer, &data->damage, WLR_RENDER_BLEND_MODE_NONE);
  data->sampled_earlier = true;
  render_workspace_scene(options, data);
  return false;
}

bool render_emits_sample(struct wlr_scene_buffer* scene_buffer, const struct render_data* data) {
  const uint64_t output = UINT64_C(1) << data->output->index;
  if (data->suppress_sample
      || (data->sampled_earlier && !(data->capture_exclusion && !(scene_buffer->capture_outputs & output)))
      || data->backdrop_group != NULL
      || workspace_repeated(&scene_buffer->node, data)) {
    return false;
  }
  if (data->capture_exclusion && data->effect_capture) {
    scene_buffer->capture_outputs |= output;
  }
  return true;
}

struct wlr_buffer* umbrielfx_scene_snapshot(
    struct wlr_scene_output* output, struct wlr_scene_node* root,
    const struct wlr_scene_output_state_options* scene_options, struct wlr_box* bounds
) {
  struct wlr_output* target = output->output;
  struct wlr_scene* scene = root != NULL ? scene_node_get_root(root) : output->scene;
  if (!target->enabled
      || !wlr_renderer_is_fx(target->renderer)
      || scene->capture_policy_failed
      || scene->update_batch_depth != 0) {
    return NULL;
  }
  struct wlr_box logical = {.x = output->x, .y = output->y};
  int width, height;
  if (scene != output->scene) {
    if (root != &scene->tree.node) {
      return NULL;
    }
    scene_capture_extents(root, &logical);
    double w = ceil(logical.width * (double)target->scale);
    double h = ceil(logical.height * (double)target->scale);
    if (w <= 0 || h <= 0 || w > INT32_MAX || h > INT32_MAX) {
      return NULL;
    }
    width = (int)w;
    height = (int)h;
  } else {
    wlr_output_effective_resolution(target, &logical.width, &logical.height);
    wlr_output_transformed_resolution(target, &width, &height);
  }
  if ((int64_t)width * height > 64 * 1024 * 1024) {
    return NULL;
  }

  // Never read the scanout buffer. It may contain excluded surfaces, a hardware
  // transform or display-specific color encoding. Render upright into an SDR target.
  struct fx_renderer* renderer = fx_get_renderer(target->renderer);
  const struct wlr_drm_format* format = wlr_drm_format_set_get(&renderer->render_formats, DRM_FORMAT_XRGB8888);
  if (format == NULL) {
    return NULL;
  }
  struct wlr_buffer* buffer = wlr_allocator_create_buffer(target->allocator, width, height, format);
  if (buffer == NULL) {
    return NULL;
  }
  const struct wlr_buffer_pass_options options = {0};
  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(target->renderer, buffer, &options);
  if (pass == NULL) {
    wlr_buffer_drop(buffer);
    return NULL;
  }
  struct scene_output_effects* effects = root == NULL ? scene_output_effects_get(output, false) : NULL;
  struct render_data data = {
      .transform = WL_OUTPUT_TRANSFORM_NORMAL,
      .scale = target->scale,
      .logical = logical,
      .trans_width = width,
      .trans_height = height,
      .output = output,
      .render_pass = pass,
      .suppress_sample = true,
      .effect_capture = true,
      .include_capture_effects = effects == NULL || effects->in_capture,
      .capture_exclusion = true,
      .effects = scene_effects_get(scene, false),
  };
  if (effects != NULL) {
    memcpy(data.audio, effects->audio, sizeof(data.audio));
  }
  struct fx_gles_render_pass* fx = fx_get_render_pass(pass);
  fx->require_animation_success = true;
  pixman_region32_init_rect(&data.damage, 0, 0, width, height);
  render_background(pass, scene, buffer, &data.damage, WLR_RENDER_BLEND_MODE_NONE);
  bool ok = render_capture_scene(root != NULL ? root : &scene->tree.node, &data, scene_options);
  if (ok) {
    render_output_effects(effects, &data);
    render_output_zoom(effects, &data);
    ok = !fx->animation_failed;
  }
  pixman_region32_fini(&data.damage);
  if (!wlr_render_pass_submit(pass) || !ok) {
    wlr_buffer_drop(buffer);
    return NULL;
  }
  *bounds = logical;
  return buffer;
}

struct wlr_buffer* umbrielfx_cursor_snapshot(struct wlr_output_cursor* cursor) {
  struct wlr_output* output = cursor->output;
  if (!cursor->enabled
      || !cursor->visible
      || cursor->texture == NULL
      || !wlr_renderer_is_fx(output->renderer)
      || cursor->width == 0
      || cursor->height == 0
      || cursor->width > 1024
      || cursor->height > 1024) {
    return NULL;
  }
  struct fx_renderer* renderer = fx_get_renderer(output->renderer);
  const struct wlr_drm_format* format = wlr_drm_format_set_get(&renderer->render_formats, DRM_FORMAT_ARGB8888);
  if (format == NULL) {
    return NULL;
  }
  struct wlr_buffer* buffer = wlr_allocator_create_buffer(output->allocator, cursor->width, cursor->height, format);
  if (buffer == NULL) {
    return NULL;
  }
  struct wlr_render_pass* pass = wlr_renderer_begin_buffer_pass(output->renderer, buffer, NULL);
  if (pass == NULL) {
    wlr_buffer_drop(buffer);
    return NULL;
  }
  const struct wlr_render_texture_options options = {
      .texture = cursor->texture,
      .src_box = cursor->src_box,
      .dst_box = {.width = buffer->width, .height = buffer->height},
      .transform = wlr_output_transform_invert(cursor->transform),
      .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      .wait_timeline = cursor->wait_timeline,
      .wait_point = cursor->wait_point,
  };
  wlr_render_pass_add_texture(pass, &options);
  if (!wlr_render_pass_submit(pass)) {
    wlr_buffer_drop(buffer);
    return NULL;
  }
  return buffer;
}

static bool
capture_blur_iterator(struct wlr_scene_node* node, int lx, int ly, const pixman_region32_t* clip, void* data) {
  return node->type == WLR_SCENE_NODE_BLUR && !umbrielfx_scene_node_capture_excluded(node);
}

bool capture_list_has_blur(struct wlr_scene_output* scene_output, struct wlr_box box) {
  return scene_nodes_in_box(&scene_output->scene->tree.node, &box, capture_blur_iterator, NULL);
}
