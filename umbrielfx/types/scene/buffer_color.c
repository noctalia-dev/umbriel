#include "types/scene/buffer_color.h"

#include "types/wlr_scene.h"
#include "umbrielfx/types/scene/buffer.h"

#include <assert.h>
#include <math.h>
#include <string.h>
#include <wlr/render/color.h>

bool scene_buffer_has_custom_color(const struct wlr_scene_buffer* scene_buffer) {
  return scene_buffer->luminance_multiplier != 1.0f
      || scene_buffer->has_custom_primaries
      || scene_buffer->luminances.reference > 0.0f
      || scene_buffer->absolute_luminance
      || scene_buffer->transfer_function_power > 0.0f
      || scene_buffer->decode_transform != NULL;
}

void wlr_scene_buffer_set_transfer_function_power(struct wlr_scene_buffer* scene_buffer, float power) {
  if (!isfinite(power) || power < 0.0f) {
    power = 0.0f;
  }
  if (scene_buffer->transfer_function_power == power) {
    return;
  }

  scene_buffer->transfer_function_power = power;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_decode_transform(
    struct wlr_scene_buffer* scene_buffer, struct wlr_color_transform* transform
) {
  if (scene_buffer->decode_transform == transform) {
    return;
  }

  if (transform != NULL) {
    wlr_color_transform_ref(transform);
  }
  if (scene_buffer->decode_transform != NULL) {
    wlr_color_transform_unref(scene_buffer->decode_transform);
  }
  scene_buffer->decode_transform = transform;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_luminance_multiplier(struct wlr_scene_buffer* scene_buffer, float multiplier) {
  assert(isfinite(multiplier) && multiplier > 0.0f);
  if (scene_buffer->luminance_multiplier == multiplier) {
    return;
  }

  scene_buffer->luminance_multiplier = multiplier;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_custom_primaries(
    struct wlr_scene_buffer* scene_buffer, const struct wlr_color_primaries* primaries
) {
  bool enabled = primaries != NULL;
  if (scene_buffer->has_custom_primaries == enabled
      && (!enabled || memcmp(&scene_buffer->custom_primaries, primaries, sizeof(*primaries)) == 0)) {
    return;
  }
  scene_buffer->has_custom_primaries = enabled;
  scene_buffer->custom_primaries = enabled ? *primaries : (struct wlr_color_primaries){0};
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_luminances(
    struct wlr_scene_buffer* scene_buffer, const struct wlr_color_luminances* luminances, bool absolute
) {
  struct wlr_color_luminances value = luminances != NULL ? *luminances : (struct wlr_color_luminances){0};
  if (memcmp(&scene_buffer->luminances, &value, sizeof(value)) == 0 && scene_buffer->absolute_luminance == absolute) {
    return;
  }
  scene_buffer->luminances = value;
  scene_buffer->absolute_luminance = absolute;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_copy_color(struct wlr_scene_buffer* dst, const struct wlr_scene_buffer* src) {
  wlr_scene_buffer_set_transfer_function(dst, src->transfer_function);
  wlr_scene_buffer_set_transfer_function_power(dst, src->transfer_function_power);
  wlr_scene_buffer_set_decode_transform(dst, src->decode_transform);
  wlr_scene_buffer_set_primaries(dst, src->primaries);
  wlr_scene_buffer_set_custom_primaries(dst, src->has_custom_primaries ? &src->custom_primaries : NULL);
  wlr_scene_buffer_set_luminances(dst, &src->luminances, src->absolute_luminance);
  wlr_scene_buffer_set_luminance_multiplier(dst, src->luminance_multiplier);
  wlr_scene_buffer_set_color_encoding(dst, src->color_encoding);
  wlr_scene_buffer_set_color_range(dst, src->color_range);
}
