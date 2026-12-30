#include "types/scene/output_repeat.h"

#include <wlr/render/swapchain.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_output.h>

void scene_output_set_repeat_buffer(struct wlr_scene_output* scene_output, struct wlr_buffer* buffer) {
  if (buffer == scene_output->repeat_buffer) {
    return;
  }
  if (buffer != NULL) {
    wlr_buffer_lock(buffer);
  }
  if (scene_output->repeat_buffer != NULL) {
    wlr_buffer_unlock(scene_output->repeat_buffer);
  }
  scene_output->repeat_buffer = buffer;
}

bool scene_output_can_repeat(
    const struct wlr_scene_output* scene_output, const struct wlr_output_state* state,
    const struct wlr_scene_output_state_options* options, const struct wlr_color_transform* gamma_lut
) {
  struct wlr_swapchain* repeat_swapchain =
      options->swapchain != NULL ? options->swapchain : scene_output->output->swapchain;
  return scene_output->repeat_buffer != NULL
      // A newer composition that was never committed already consumed the ring damage.
      && scene_output->repeat_buffer == scene_output->composed_buffer
      && repeat_swapchain != NULL
      && wlr_swapchain_has_buffer(repeat_swapchain, scene_output->repeat_buffer)
      && pixman_region32_empty(&scene_output->pending_commit_damage)
      // Damage added to the ring alone, such as a requested full repaint,
      // must still be composed.
      && pixman_region32_empty(&scene_output->damage_ring.current)
      && (state->committed & ~WLR_OUTPUT_STATE_DAMAGE) == 0
      // Screencopy and image capture wait for a freshly composed frame.
      && scene_output->output->attach_render_locks == 0
      && !options->capture_sdr
      && !options->effect_capture_pending
      && !options->capture_exclusion
      && options->workspace_from == NULL
      && options->workspace_to == NULL
      && options->color_transform == scene_output->prev_supplied_color_transform
      && gamma_lut == scene_output->prev_gamma_lut_color_transform;
}
