#include "render/fx_renderer/animation_history.h"

#include "render/fx_renderer/fx_renderer.h"
#include "render/pass.h"
#include "umbrielfx/render/fx_renderer/fx_renderer.h"

#include <stdlib.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_output.h>

struct fx_animation_history_update {
  struct wl_list link;
  struct fx_animation_output_history* history;
  unsigned previous;
  // Commits `result_key` instead of promoting `previous`.
  bool result;
  struct fx_effect_cache_key result_key;
  enum wlr_color_transfer_function result_sdr_tf;
  bool result_linear;
};

static void animation_history_drop_buffer(struct fx_framebuffer** buffer) {
  if (*buffer == NULL) {
    return;
  }
  wlr_buffer_drop((*buffer)->buffer);
  *buffer = NULL;
}

static void animation_output_history_drop_buffers(struct fx_animation_output_history* output_history) {
  animation_history_drop_buffer(&output_history->buffers[0]);
  animation_history_drop_buffer(&output_history->buffers[1]);
  animation_history_drop_buffer(&output_history->result);
  output_history->valid = false;
  output_history->result_valid = false;
  output_history->has_last_key = false;
  output_history->allocation_failed = false;
}

static void animation_output_history_destroy(struct fx_animation_output_history* output_history) {
  if (output_history->renderer != NULL) {
    animation_output_history_drop_buffers(output_history);
    wl_list_remove(&output_history->renderer_destroy.link);
  }
  if (output_history->output != NULL) {
    wl_list_remove(&output_history->output_destroy.link);
  }
  wl_list_remove(&output_history->link);
  free(output_history);
}

static void animation_history_handle_output_destroy(struct wl_listener* listener, void* data) {
  struct fx_animation_output_history* output_history = wl_container_of(listener, output_history, output_destroy);
  output_history->output = NULL;
  wl_list_remove(&output_history->output_destroy.link);
  animation_output_history_destroy(output_history);
}

static void animation_history_handle_renderer_destroy(struct wl_listener* listener, void* data) {
  struct fx_animation_output_history* output_history = wl_container_of(listener, output_history, renderer_destroy);
  output_history->renderer = NULL;
  output_history->buffers[0] = NULL;
  output_history->buffers[1] = NULL;
  output_history->result = NULL;
  output_history->valid = false;
  output_history->result_valid = false;
  output_history->has_last_key = false;
  output_history->allocation_failed = false;
  wl_list_remove(&output_history->renderer_destroy.link);
}

void fx_animation_history_init(struct fx_animation_history* history) {
  *history = (struct fx_animation_history){0};
  wl_list_init(&history->outputs);
}

void fx_animation_history_finish(struct fx_animation_history* history) {
  for (unsigned i = 0; i < history->pass_count; ++i) {
    fx_animation_history_finish(&history->passes[i]);
  }
  free(history->passes);
  history->passes = NULL;
  history->pass_count = 0;
  struct fx_animation_output_history *output_history, *tmp;
  wl_list_for_each_safe(output_history, tmp, &history->outputs, link) {
    animation_output_history_destroy(output_history);
  }
  wl_list_init(&history->outputs);
}

void fx_animation_history_reset(struct fx_animation_history* history) { fx_animation_history_finish(history); }

void fx_animation_history_reset_role(struct fx_animation_history* history, struct wlr_output* output, unsigned role) {
  for (unsigned i = 0; i < history->pass_count; ++i) {
    fx_animation_history_reset_role(&history->passes[i], output, role);
  }
  struct fx_animation_output_history *output_history, *tmp;
  wl_list_for_each_safe(output_history, tmp, &history->outputs, link) {
    if (output_history->role == role && (output == NULL || output_history->output == output)) {
      animation_output_history_destroy(output_history);
    }
  }
}

void fx_animation_output_history_drop_result(struct fx_animation_output_history* output_history) {
  animation_history_drop_buffer(&output_history->result);
  output_history->result_valid = false;
  output_history->has_last_key = false;
}

void fx_animation_history_move(struct fx_animation_history* destination, struct fx_animation_history* source) {
  fx_animation_history_finish(destination);
  destination->passes = source->passes;
  destination->pass_count = source->pass_count;
  source->passes = NULL;
  source->pass_count = 0;
  while (!wl_list_empty(&source->outputs)) {
    struct fx_animation_output_history* output_history = wl_container_of(source->outputs.next, output_history, link);
    wl_list_remove(&output_history->link);
    wl_list_insert(destination->outputs.prev, &output_history->link);
    // A kept result is keyed by its node's inputs, which the destination does not share.
    fx_animation_output_history_drop_result(output_history);
  }
}

void fx_animation_history_drop_results(struct fx_animation_history* history, struct wlr_output* output) {
  struct fx_animation_output_history* output_history;
  wl_list_for_each(output_history, &history->outputs, link) {
    if (output_history->output == output) {
      fx_animation_output_history_drop_result(output_history);
    }
  }
}

bool fx_animation_history_has_results(const struct fx_animation_history* history, const struct wlr_output* output) {
  const struct fx_animation_output_history* output_history;
  wl_list_for_each(output_history, &history->outputs, link) {
    if (output_history->output == output && output_history->result != NULL) {
      return true;
    }
  }
  return false;
}

struct fx_animation_output_history* fx_animation_history_get_output(
    struct fx_animation_history* history, struct wlr_output* output, struct fx_renderer* renderer, unsigned role,
    bool create
) {
  struct fx_animation_output_history* output_history;
  wl_list_for_each(output_history, &history->outputs, link) {
    if (output_history->output == output && output_history->role == role) {
      if (output_history->renderer == renderer) {
        return output_history;
      }
      if (output_history->renderer != NULL) {
        animation_output_history_drop_buffers(output_history);
        wl_list_remove(&output_history->renderer_destroy.link);
      }
      output_history->renderer = renderer;
      output_history->allocation_failed = false;
      output_history->renderer_destroy.notify = animation_history_handle_renderer_destroy;
      wl_signal_add(&renderer->wlr_renderer.events.destroy, &output_history->renderer_destroy);
      return output_history;
    }
  }
  if (!create) {
    return NULL;
  }
  output_history = calloc(1, sizeof(*output_history));
  if (output_history == NULL) {
    return NULL;
  }
  output_history->output = output;
  output_history->role = role;
  output_history->renderer = renderer;
  output_history->output_destroy.notify = animation_history_handle_output_destroy;
  output_history->renderer_destroy.notify = animation_history_handle_renderer_destroy;
  wl_signal_add(&output->events.destroy, &output_history->output_destroy);
  wl_signal_add(&renderer->wlr_renderer.events.destroy, &output_history->renderer_destroy);
  wl_list_insert(&history->outputs, &output_history->link);
  return output_history;
}

bool fx_animation_history_matches(
    const struct fx_animation_output_history* output_history, uint32_t format, enum wl_output_transform transform
) {
  return output_history->format == format && output_history->transform == transform;
}

void fx_animation_history_set_format(
    struct fx_animation_output_history* output_history, uint32_t format, enum wl_output_transform transform
) {
  animation_output_history_drop_buffers(output_history);
  output_history->format = format;
  output_history->transform = transform;
}

static struct fx_animation_history_update*
animation_history_get_update(struct fx_gles_render_pass* pass, struct fx_animation_output_history* output_history) {
  struct fx_animation_history_update* update;
  wl_list_for_each(update, &pass->animation_history_updates, link) {
    if (update->history == output_history) {
      return update;
    }
  }
  update = calloc(1, sizeof(*update));
  if (update == NULL) {
    return NULL;
  }
  update->history = output_history;
  wl_list_insert(pass->animation_history_updates.prev, &update->link);
  return update;
}

bool fx_animation_history_queue_update(
    struct fx_gles_render_pass* pass, struct fx_animation_output_history* output_history, unsigned previous
) {
  struct fx_animation_history_update* update = animation_history_get_update(pass, output_history);
  if (update == NULL) {
    return false;
  }
  update->previous = previous;
  return true;
}

bool fx_animation_history_queue_result(
    struct fx_gles_render_pass* pass, struct fx_animation_output_history* output_history,
    const struct fx_effect_cache_key* key, enum wlr_color_transfer_function sdr_tf, bool linear
) {
  struct fx_animation_history_update* update = animation_history_get_update(pass, output_history);
  if (update == NULL) {
    return false;
  }
  update->result = true;
  update->result_key = *key;
  update->result_sdr_tf = sdr_tf;
  update->result_linear = linear;
  return true;
}

void fx_animation_history_commit_updates(struct fx_gles_render_pass* pass, bool success) {
  struct fx_animation_history_update *update, *tmp;
  wl_list_for_each_safe(update, tmp, &pass->animation_history_updates, link) {
    if (success && update->result) {
      update->history->result_key = update->result_key;
      update->history->result_sdr_tf = update->result_sdr_tf;
      update->history->result_linear = update->result_linear;
      update->history->result_valid = true;
    } else if (success) {
      update->history->previous = update->previous;
      update->history->valid = true;
    }
    wl_list_remove(&update->link);
    free(update);
  }
}
