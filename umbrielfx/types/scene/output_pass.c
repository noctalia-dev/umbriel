#include "types/scene/output_pass.h"

#include "render/fx_renderer/fx_renderer.h"
#include "render/tracy.h"
#include "types/scene/blur_damage.h"
#include "types/scene/effects.h"
#include "types/scene/render_capture.h"
#include "umbrielfx/render/fx_renderer/fx_offscreen_buffers.h"
#include "umbrielfx/render/fx_renderer/fx_renderer.h"
#include "umbrielfx/render/pass.h"
#include "umbrielfx/types/fx/blur_data.h"
#include "umbrielfx/types/scene/output.h"

#include <wlr/render/swapchain.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_output.h>

bool scene_output_defers_scratch(
    const struct wlr_scene_output* scene_output, const struct wlr_scene_output_state_options* options
) {
  return options->defer_scratch_retirement && is_scene_blur_enabled(&scene_output->scene->blur_data);
}

struct wlr_render_pass* scene_output_begin_pass(
    const struct render_data* data, struct wlr_buffer* buffer, const struct wlr_buffer_pass_options* pass_options,
    const struct capture_composition* capture, struct scene_blur_usage* usage
) {
  struct wlr_scene_output* scene_output = data->output;
  struct wlr_output* output = scene_output->output;
  if (!wlr_renderer_is_fx(output->renderer)) {
    return wlr_renderer_begin_buffer_pass(output->renderer, buffer, pass_options);
  }
  usage->samples_composition =
      (is_scene_blur_enabled(&scene_output->scene->blur_data) || (data->effects != NULL && data->effects->backdrop > 0))
      && (blur_samples_composition(
              scene_output, buffer, usage, pass_options->color_transform != NULL,
              capture->unfiltered || data->transient_effects || data->persistent_visible
          )
          || (capture->unfiltered && data->capture_exclusion && capture_list_has_blur(scene_output, data->logical)));
  return usage->samples_composition ? fx_renderer_begin_offscreen_output_buffer_pass(output, buffer, pass_options)
                                    : fx_renderer_begin_output_buffer_pass(output, buffer, pass_options);
}

struct fx_framebuffer* scene_output_prepare_pass(
    struct render_data* data, struct wlr_output_state* state, const struct wlr_scene_output_state_options* options,
    const struct scene_blur_usage* usage, struct fx_offscreen_buffers* fbos, const struct wlr_box* rebuild_box
) {
  struct wlr_output* output = data->output->output;
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(data->render_pass);
  fx_pass->require_animation_success = options->require_animation_success || options->workspace_from != NULL;
  if (fx_pass->require_animation_success) {
    // Discard errors predating this composition; only this frame may reject it.
    while (glGetError() != GL_NO_ERROR) {
    }
  }
  fx_pass->skip_optimized_no_blur = !usage->has_partial_optimized;
  fx_pass->defer_scratch_retirement = scene_output_defers_scratch(data->output, options);
  fx_pass->output_buffer->capture_sdr = options->capture_sdr && fx_pass->has_color_transform;
  const bool compensate_blur = scene_output_prepare_blur_damage(data, state, usage, fbos, rebuild_box);

  if (fx_pass->has_blur || data->transient_effects || data->persistent_visible) {
    TRACY_ZONE_START_N("fx_render_pass_init_offscreen_buffers");
    TRACY_ZONE_TEXT(output->name, strlen(output->name));
    const bool initialized = fx_render_pass_init_offscreen_buffers(data->render_pass, output);
    TRACY_ZONE_END;
    if (!initialized) {
      fx_pass->animation_failed = true;
      fx_pass->has_blur = false;
      return NULL;
    }
  }
  if (!compensate_blur) {
    return NULL;
  }
  // Capture the padding pixels around the blur where artifacts will be drawn.
  struct fx_framebuffer* saved = fx_render_pass_blur_saved_pixels_buffer(fx_pass);
  if (saved != NULL) {
    fx_render_pass_read_to_buffer(fx_pass, &fx_pass->blur_padding_region, saved, fx_pass->buffer);
  }
  return saved;
}

struct wlr_render_pass*
wlr_scene_output_begin_final_pass(struct wlr_scene_output* scene_output, struct wlr_output_state* state) {
  struct wlr_output* output = scene_output->output;
  if (scene_output->combined_color_transform == NULL) {
    // An HDR output without a composed frame cannot safely display raw SDR pixels.
    return output->image_description == NULL ? wlr_output_begin_render_pass(output, state, NULL) : NULL;
  }

  if (!wlr_output_configure_primary_swapchain(output, state, &output->swapchain)) {
    return NULL;
  }
  struct wlr_buffer* buffer = wlr_swapchain_acquire(output->swapchain);
  if (buffer == NULL) {
    return NULL;
  }
  const struct wlr_buffer_pass_options options = {.color_transform = scene_output->combined_color_transform};
  struct wlr_render_pass* pass = fx_renderer_begin_output_buffer_pass(output, buffer, &options);
  if (pass != NULL) {
    wlr_output_state_set_buffer(state, buffer);
  }
  wlr_buffer_unlock(buffer);
  return pass;
}
