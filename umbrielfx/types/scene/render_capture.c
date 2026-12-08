#include "types/scene/render_capture.h"

#include "types/scene/blur_damage.h"
#include "types/scene/presentation.h"
#include "types/wlr_scene.h"
#include "umbrielfx/render/pass.h"
#include "umbrielfx/types/scene_capture.h"
#include "umbrielfx/types/wlr_scene.h"
#include "util/array.h"

#include <pixman.h>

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

bool render_capture_exclusion(struct render_data* data, const struct wlr_scene_output_state_options* options) {
  struct capture_list list = {.box = data->logical};
  wl_array_init(&list.entries);
  wl_array_init(&list.regions);
  scene_nodes_in_box(&data->output->scene->tree.node, &list.box, capture_list_iterator, &list);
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
    const struct scene_blur_usage capture_blur =
        scene_entries_classify_blur(data->output->scene, data->effects, entries, count);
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
static bool
capture_blur_iterator(struct wlr_scene_node* node, int lx, int ly, const pixman_region32_t* clip, void* data) {
  return node->type == WLR_SCENE_NODE_BLUR && !umbrielfx_scene_node_capture_excluded(node);
}

bool capture_list_has_blur(struct wlr_scene_output* scene_output, struct wlr_box box) {
  return scene_nodes_in_box(&scene_output->scene->tree.node, &box, capture_blur_iterator, NULL);
}
