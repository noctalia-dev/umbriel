#include "types/scene/workspace_render.h"

#include "render/fx_renderer/effect.h"
#include "render/fx_renderer/fx_renderer.h"
#include "types/scene/background.h"
#include "types/scene/effects.h"
#include "types/scene/render_animation.h"
#include "umbrielfx/render/pass.h"

#include <stddef.h>

static const void* workspace_group(struct wlr_scene_node* node) {
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    struct scene_animation* animation = scene_animation_get(node);
    if (animation != NULL && animation->isolation_group != NULL) {
      return animation->isolation_group;
    }
  }
  return NULL;
}

bool workspace_repeated(struct wlr_scene_node* node, const struct render_data* data) {
  return data->workspace_second && (data->workspace_same || workspace_group(node) == NULL);
}

bool excluded_from_backdrop(struct wlr_scene_node* node, const void* group) {
  if (group == NULL) {
    return false;
  }
  const void* owner = workspace_group(node);
  return owner != NULL && owner != group;
}

void render_workspace_scene(const struct wlr_scene_output_state_options* options, const struct render_data* data) {
  if (options->workspace_from == NULL) {
    render_animated_range(data->entries, data->entry_count - 1, 0, NULL, data);
    return;
  }
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  struct scene_animation* from = scene_animation_get(options->workspace_from);
  struct scene_animation* to = options->workspace_to != NULL ? scene_animation_get(options->workspace_to) : from;
  if (from == NULL || to == NULL || from->isolation_group == NULL || to->isolation_group == NULL) {
    pass->animation_failed = true;
    return;
  }
  const unsigned slot = from->isolation_slot;
  if (from->shaders[slot] == NULL || from->shaders[slot]->renderer != pass->buffer->renderer) {
    pass->animation_failed = true;
    return;
  }
  const struct fx_effect_composite composite = {
      .shader = from->shaders[slot],
      .parameters = &from->parameters[slot],
      .audio = data->audio,
      .box = {.width = pass->buffer->buffer->width, .height = pass->buffer->buffer->height},
      .logical_box = {.width = data->logical.width, .height = data->logical.height},
      .transform = data->transform,
      .capture_clip = &data->damage,
      .output_clip = &data->damage,
      .history = &from->histories[slot],
      .output = data->output->output,
      .update_history = true,
      .replace = true,
      .role = data->effect_capture ? 1 : 0,
  };
  for (unsigned face = 0; face < 2; face++) {
    if (!fx_render_pass_begin_animation(pass)) {
      if (face != 0) {
        // Unwind the first capture; strict submission rejects this frame.
        fx_render_pass_end_capture(pass, &composite.box, &data->damage);
      }
      return;
    }
    struct render_data source = *data;
    source.workspace_group = face == 0 ? from->isolation_group : to->isolation_group;
    source.workspace_second = face != 0;
    source.workspace_same = from->isolation_group == to->isolation_group;
    render_background(
        data->render_pass, data->output->scene, pass->buffer->buffer, &data->damage, WLR_RENDER_BLEND_MODE_NONE
    );
    render_animated_range(data->entries, data->entry_count - 1, 0, NULL, &source);
  }
  fx_render_pass_end_workspace(pass, &composite);
}
