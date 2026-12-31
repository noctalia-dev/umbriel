#include "types/scene/output_color.h"

#include "render/fx_renderer/fx_renderer.h"
#include "types/scene/blur_damage.h"
#include "types/wlr_scene.h"
#include "umbrielfx/render/fx_renderer/fx_offscreen_buffers.h"
#include "umbrielfx/types/scene/output.h"

#include <assert.h>
#include <math.h>
#include <string.h>
#include <wlr/types/wlr_output.h>

bool scene_output_hdr_white_point_active(
    const struct wlr_scene_output* scene_output, const struct wlr_output_image_description* description
) {
  return scene_output->hdr_white_point_active
      && description != NULL
      && description->transfer_function == WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ;
}

void scene_output_update_hdr_white_point_cursor(
    struct wlr_scene_output* scene_output, const struct wlr_output_image_description* description, bool enabled
) {
  // A white-point adjustment on PQ needs software cursors so the cursor gets the same display transform.
  const bool lock = enabled && scene_output_hdr_white_point_active(scene_output, description);
  if (lock == scene_output->hdr_white_point_cursor_locked) {
    return;
  }

  wlr_output_lock_software_cursors(scene_output->output, lock);
  scene_output->hdr_white_point_cursor_locked = lock;
}

void wlr_scene_output_set_sdr_white_level(struct wlr_scene_output* scene_output, float nits) {
  assert(isfinite(nits) && nits >= 0.0f);
  if (scene_output->sdr_white_level == nits) {
    return;
  }

  scene_output->sdr_white_level = nits;
  scene_output->color_transform_dirty = true;
  scene_output_damage_whole(scene_output);
}

bool wlr_scene_output_set_sdr_transfer_function(
    struct wlr_scene_output* scene_output, enum wlr_color_transfer_function transfer_function
) {
  if (fx_output_get_sdr_transfer_function(scene_output->output) == transfer_function) {
    return true;
  }
  if (!fx_output_set_sdr_transfer_function(scene_output->output, transfer_function)) {
    return false;
  }
  fx_offscreen_buffers_invalidate_blend(scene_output->output);
  fx_renderer_clear_output_effect_buffers(scene_output->output);
  struct wlr_box output_box = {.x = scene_output->x, .y = scene_output->y};
  wlr_output_effective_resolution(scene_output->output, &output_box.width, &output_box.height);
  scene_output_mark_optimized_blur_dirty(&output_box, &scene_output->scene->tree.node, true, NULL);
  scene_output_damage_whole(scene_output);
  return true;
}

void wlr_scene_output_set_hdr_white_point(struct wlr_scene_output* scene_output, const float srgb_white[static 3]) {
  bool active = false;
  bool changed = false;
  for (size_t i = 0; i < 3; ++i) {
    assert(isfinite(srgb_white[i]) && srgb_white[i] >= 0.0f && srgb_white[i] <= 1.0f);
    active |= srgb_white[i] != 1.0f;
    changed |= scene_output->hdr_white_point[i] != srgb_white[i];
  }
  if (!changed) {
    scene_output_update_hdr_white_point_cursor(
        scene_output, scene_output->output->image_description, scene_output->output->enabled
    );
    return;
  }

  memcpy(scene_output->hdr_white_point, srgb_white, sizeof(scene_output->hdr_white_point));
  scene_output->hdr_white_point_active = active;
  scene_output->color_transform_dirty = true;
  scene_output_update_hdr_white_point_cursor(
      scene_output, scene_output->output->image_description, scene_output->output->enabled
  );
  scene_output_damage_whole(scene_output);
}
