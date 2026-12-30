#include "types/scene/direct_scanout.h"

#include "types/scene/output_color.h"
#include "types/scene/presentation.h"
#include "types/scene/visibility.h"
#include "types/wlr_output.h"
#include "types/wlr_scene.h"
#include "umbrielfx/types/scene/direct_scanout.h"

#include <pixman.h>
#include <wlr/types/wlr_output.h>

void wlr_scene_output_set_direct_scanout_enabled(struct wlr_scene_output* scene_output, bool enabled) {
  if (scene_output->direct_scanout_enabled == enabled) {
    return;
  }

  scene_output->direct_scanout_enabled = enabled;
  scene_output_damage_whole(scene_output);
}

enum wlr_scene_direct_scanout_status
wlr_scene_output_direct_scanout_status(const struct wlr_scene_output* scene_output) {
  return scene_output->direct_scanout_status;
}

struct wlr_scene_buffer* wlr_scene_output_direct_scanout_buffer(const struct wlr_scene_output* scene_output) {
  return scene_output->direct_scanout_buffer;
}

// A topmost opaque buffer covering the whole output hides every entry below it.
// Keep direct scan-out eligible when stale blur/backdrop entries remain in the
// render list, as long as they cannot contribute a pixel.
static bool scene_entry_is_opaque_full_output(const struct render_data* data, const struct render_list_entry* entry) {
  struct wlr_scene_node* node = entry->node;
  if (node->type != WLR_SCENE_NODE_BUFFER) {
    return false;
  }
  const struct wlr_box output_box = data->logical;
  const pixman_box32_t output_region = {
      .x1 = output_box.x,
      .y1 = output_box.y,
      .x2 = output_box.x + output_box.width,
      .y2 = output_box.y + output_box.height,
  };
  if (pixman_region32_contains_rectangle(&node->visible, &output_region) != PIXMAN_REGION_IN) {
    return false;
  }
  pixman_region32_t opaque;
  pixman_region32_init(&opaque);
  scene_node_opaque_region(data->effects, node, entry->x, entry->y, &opaque);
  const bool opaque_output = pixman_region32_contains_rectangle(&opaque, &output_region) == PIXMAN_REGION_IN;
  pixman_region32_fini(&opaque);
  return opaque_output;
}

enum wlr_scene_direct_scanout_status scene_output_scanout_status(
    const struct render_data* data, const struct wlr_output_state* state,
    const struct wlr_scene_output_state_options* options, bool render_gamma_lut
) {
  const struct wlr_scene_output* scene_output = data->output;
  // The policy comes first: an output with scanout turned off reports that, whatever else is on screen.
  if (!scene_output->scene->direct_scanout || !scene_output->direct_scanout_enabled) {
    return WLR_SCENE_DIRECT_SCANOUT_DISABLED;
  }
  if (options->capture_sdr || options->capture_exclusion) {
    return WLR_SCENE_DIRECT_SCANOUT_CAPTURE;
  }
  if (options->color_transform != NULL
      || render_gamma_lut
      || scene_output_hdr_white_point_active(
          scene_output, output_pending_image_description(scene_output->output, state)
      )) {
    return WLR_SCENE_DIRECT_SCANOUT_COLOR;
  }
  if (data->entry_count == 0) {
    return WLR_SCENE_DIRECT_SCANOUT_NO_CANDIDATE;
  }
  if (data->entry_count > 1 && !scene_entry_is_opaque_full_output(data, &data->entries[0])) {
    return WLR_SCENE_DIRECT_SCANOUT_COMPOSITED;
  }
  if (scene_output->scene->debug_damage_option == WLR_SCENE_DEBUG_DAMAGE_HIGHLIGHT) {
    return WLR_SCENE_DIRECT_SCANOUT_DEBUG_DAMAGE;
  }
  return WLR_SCENE_DIRECT_SCANOUT_ACTIVE;
}

enum wlr_scene_direct_scanout_status
scene_entry_scanout_status(const struct render_list_entry* entry, const struct render_data* data) {
  struct wlr_scene_node* node = entry->node;
  if (data->transient_effects || data->persistent_visible || scene_presentation_transform(node).active) {
    return WLR_SCENE_DIRECT_SCANOUT_EFFECTS;
  }
  if (node->type != WLR_SCENE_NODE_BUFFER) {
    return WLR_SCENE_DIRECT_SCANOUT_NO_CANDIDATE;
  }
  // Direct scanout bypasses node->visible, so a node cropped by an ancestor
  // tree clip has to be composited instead. A no-op clip leaves the visible
  // region covering the whole node, which stays eligible.
  int width, height;
  scene_node_get_size(node, &width, &height);
  pixman_region32_t node_region;
  pixman_region32_init_rect(&node_region, entry->x, entry->y, width, height);
  const bool fully_visible = pixman_region32_equal(&node_region, &node->visible);
  pixman_region32_fini(&node_region);
  return fully_visible ? WLR_SCENE_DIRECT_SCANOUT_ACTIVE : WLR_SCENE_DIRECT_SCANOUT_CROPPED;
}
