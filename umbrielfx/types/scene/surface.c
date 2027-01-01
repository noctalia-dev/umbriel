#include "umbrielfx/types/scene/surface.h"

#include "types/scene/render.h"
#include "types/scene/update.h"
#include "types/wlr_scene.h"
#include "umbrielfx/types/scene/buffer.h"
#include "umbrielfx/types/scene_capture.h"
#include "umbrielfx/types/wlr_scene.h"

#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <wlr/types/wlr_alpha_modifier_v1.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_color_management_v1.h>
#include <wlr/types/wlr_color_representation_v1.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_fractional_scale_v1.h>
#include <wlr/types/wlr_linux_drm_syncobj_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_presentation_time.h>
#include <wlr/types/wlr_single_pixel_buffer_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/region.h>
#include <wlr/util/transform.h>

static double get_surface_preferred_buffer_scale(struct wlr_surface* surface) {
  double scale = 1;
  struct wlr_surface_output* surface_output;
  wl_list_for_each(surface_output, &surface->current_outputs, link) {
    if (surface_output->output->scale > scale) {
      scale = surface_output->output->scale;
    }
  }
  return scale;
}

// Output used for frame pacing (surface frame callbacks, presentation
// time feedback, etc), may be NULL
static struct wlr_output* get_surface_frame_pacing_output(struct wlr_surface* surface) {
  struct wlr_output* frame_pacing_output = NULL;
  struct wlr_surface_output* surface_output;
  wl_list_for_each(surface_output, &surface->current_outputs, link) {
    if (!surface_output->suspended
        && (frame_pacing_output == NULL || surface_output->output->refresh > frame_pacing_output->refresh)) {
      frame_pacing_output = surface_output->output;
    }
  }
  return frame_pacing_output;
}

static int get_tf_preference(enum wlr_color_transfer_function tf) {
  switch (tf) {
  case WLR_COLOR_TRANSFER_FUNCTION_GAMMA22:
    return 0;
  case WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ:
    return 1;
  case WLR_COLOR_TRANSFER_FUNCTION_BT1886:
  case WLR_COLOR_TRANSFER_FUNCTION_SRGB:
  case WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR:
    return -1;
  }
  abort(); // unreachable
}

static int get_primaries_preference(enum wlr_color_named_primaries primaries) {
  switch (primaries) {
  case WLR_COLOR_NAMED_PRIMARIES_SRGB:
    return 0;
  case WLR_COLOR_NAMED_PRIMARIES_BT2020:
    return 1;
  }
  abort(); // unreachable
}

static void
get_surface_preferred_image_description(struct wlr_surface* surface, struct wlr_image_description_v1_data* out) {
  struct wlr_output_image_description preferred = {
      .transfer_function = WLR_COLOR_TRANSFER_FUNCTION_GAMMA22,
      .primaries = WLR_COLOR_NAMED_PRIMARIES_SRGB,
  };

  struct wlr_surface_output* surface_output;
  wl_list_for_each(surface_output, &surface->current_outputs, link) {
    const struct wlr_output_image_description* img_desc = surface_output->output->image_description;
    if (img_desc == NULL) {
      continue;
    }
    if (get_tf_preference(preferred.transfer_function) < get_tf_preference(img_desc->transfer_function)) {
      preferred.transfer_function = img_desc->transfer_function;
    }
    if (get_primaries_preference(preferred.primaries) < get_primaries_preference(img_desc->primaries)) {
      preferred.primaries = img_desc->primaries;
    }
  }

  *out = (struct wlr_image_description_v1_data){
      .tf_named = wlr_color_manager_v1_transfer_function_from_wlr(preferred.transfer_function),
      .primaries_named = wlr_color_manager_v1_primaries_from_wlr(preferred.primaries),
  };
}

static void handle_scene_buffer_outputs_update(struct wl_listener* listener, void* data) {
  struct wlr_scene_surface* surface = wl_container_of(listener, surface, outputs_update);
  struct wlr_scene_outputs_update_event* event = data;
  struct wlr_scene* scene = scene_node_get_root(&surface->buffer->node);

  // If the surface is no longer visible on any output in the scene, keep the
  // last sent preferred configuration to avoid unnecessary redraws
  bool suspend = event->size == 0;

  // To avoid sending redundant leave/enter events when a surface is hidden and then shown
  // without moving to a different output the following policy is implemented:
  //
  // 1. When a surface transitions from being visible on >0 outputs to being visible on 0 outputs
  //    don't send any leave events.
  //
  // 2. When a surface transitions from being visible on 0 outputs to being visible on >0 outputs
  //    send leave events for all entered outputs on which the surface is no longer visible as
  //    well as enter events for any outputs not already entered.
  struct wlr_surface_output *entered_output, *tmp;
  wl_list_for_each_safe(entered_output, tmp, &surface->surface->current_outputs, link) {
    bool active = false;
    for (size_t i = 0; i < event->size; i++) {
      if (entered_output->output == event->active[i]->output) {
        active = true;
        break;
      }
    }

    struct wlr_scene_output* scene_output;
    wl_list_for_each(scene_output, &scene->outputs, link) {
      if (scene_output->output == entered_output->output) {
        entered_output->suspended = suspend;
        if (!suspend && !active) {
          wlr_surface_send_leave(surface->surface, entered_output->output);
        }
        break;
      }
    }
  }

  // No reason to update the preferred configuration if we aren't sending leave/enter events.
  if (suspend) {
    return;
  }

  for (size_t i = 0; i < event->size; i++) {
    // This function internally checks if an enter event was already sent for the output
    // to avoid sending redundant events.
    wlr_surface_send_enter(surface->surface, event->active[i]->output);
  }

  double scale = get_surface_preferred_buffer_scale(surface->surface);
  wlr_fractional_scale_v1_notify_scale(surface->surface, scale);
  wlr_surface_set_preferred_buffer_scale(surface->surface, ceil(scale));

  if (scene->color_manager_v1 != NULL) {
    struct wlr_image_description_v1_data img_desc = {0};
    get_surface_preferred_image_description(surface->surface, &img_desc);
    wlr_color_manager_v1_set_surface_preferred_image_description(scene->color_manager_v1, surface->surface, &img_desc);
  }
}

static void handle_scene_buffer_output_sample(struct wl_listener* listener, void* data) {
  struct wlr_scene_surface* surface = wl_container_of(listener, surface, output_sample);
  const struct wlr_scene_output_sample_event* event = data;
  struct wlr_output* output = event->output->output;
  if (get_surface_frame_pacing_output(surface->surface) != output
      && !umbrielfx_scene_buffer_captured(surface->buffer, event->output)) {
    return;
  }

  if (event->direct_scanout) {
    wlr_presentation_surface_scanned_out_on_output(surface->surface, output);
  } else {
    wlr_presentation_surface_textured_on_output(surface->surface, output);
  }

  struct wlr_linux_drm_syncobj_surface_v1_state* syncobj_surface_state =
      wlr_linux_drm_syncobj_v1_get_surface_state(surface->surface);
  if (syncobj_surface_state != NULL && event->release_timeline != NULL) {
    wlr_linux_drm_syncobj_v1_state_add_release_point(
        syncobj_surface_state, event->release_timeline, event->release_point, output->event_loop
    );
  }
}

static void handle_scene_buffer_frame_done(struct wl_listener* listener, void* data) {
  struct wlr_scene_surface* surface = wl_container_of(listener, surface, frame_done);
  struct wlr_scene_frame_done_event* event = data;
  if (get_surface_frame_pacing_output(surface->surface) != event->output->output
      && !umbrielfx_scene_buffer_captured(surface->buffer, event->output)) {
    return;
  }

  wlr_surface_send_frame_done(surface->surface, &event->when);
}

void wlr_scene_surface_send_frame_done(struct wlr_scene_surface* scene_surface, const struct timespec* when) {
  if (!pixman_region32_empty(&scene_surface->buffer->node.visible)) {
    wlr_surface_send_frame_done(scene_surface->surface, when);
  }
}

static void scene_surface_handle_surface_destroy(struct wl_listener* listener, void* data) {
  struct wlr_scene_surface* surface = wl_container_of(listener, surface, surface_destroy);

  wlr_scene_node_destroy(&surface->buffer->node);
}

// This is used for wlr_scene where it unconditionally locks buffers preventing
// reuse of the existing texture for shm clients. With the usage pattern of
// wlr_scene surface handling, we can mark its locked buffer as safe
// for mutation.
static void client_buffer_mark_next_can_damage(struct wlr_client_buffer* buffer) { buffer->n_ignore_locks++; }

static void scene_buffer_unmark_client_buffer(struct wlr_scene_buffer* scene_buffer) {
  if (!scene_buffer->buffer) {
    return;
  }

  struct wlr_client_buffer* buffer = wlr_client_buffer_get(scene_buffer->buffer);
  if (!buffer) {
    return;
  }

  // If the buffer was a single-pixel buffer where we cached its color
  // then it won't have been marked as damage-allowed.
  if (buffer->n_ignore_locks > 0) {
    buffer->n_ignore_locks--;
  }
}

static int min(int a, int b) { return a < b ? a : b; }

static int max(int a, int b) { return a > b ? a : b; }

struct surface_opacity {
  struct wlr_addon addon;
  float multiplier;
};

static void surface_opacity_destroy(struct wlr_addon* addon) {
  struct surface_opacity* opacity = wl_container_of(addon, opacity, addon);
  wlr_addon_finish(addon);
  free(opacity);
}

static const struct wlr_addon_interface surface_opacity_impl = {
    .name = "scene_surface_opacity",
    .destroy = surface_opacity_destroy,
};

static struct surface_opacity* surface_opacity_get(struct wlr_scene_node* node) {
  struct wlr_addon* addon = wlr_addon_find(&node->addons, &surface_opacity_impl, &surface_opacity_impl);
  if (addon == NULL) {
    return NULL;
  }
  struct surface_opacity* opacity = wl_container_of(addon, opacity, addon);
  return opacity;
}

static void surface_update_opacity(struct wlr_scene_surface* surface) {
  float resolved = 1.0f;
  for (struct wlr_scene_node* node = &surface->buffer->node; node != NULL;
       node = node->parent != NULL ? &node->parent->node : NULL) {
    const struct surface_opacity* opacity = surface_opacity_get(node);
    if (opacity != NULL) {
      resolved = opacity->multiplier;
      break;
    }
  }
  const struct wlr_alpha_modifier_surface_v1_state* client_alpha =
      wlr_alpha_modifier_v1_get_surface_state(surface->surface);
  if (client_alpha != NULL) {
    resolved *= (float)client_alpha->multiplier;
  }
  wlr_scene_buffer_set_opacity(surface->buffer, resolved);
}

void scene_node_update_surface_opacity(struct wlr_scene_node* node) {
  if (node->type == WLR_SCENE_NODE_BUFFER) {
    struct wlr_scene_surface* surface = wlr_scene_surface_try_from_buffer(wlr_scene_buffer_from_node(node));
    if (surface != NULL) {
      surface_update_opacity(surface);
    }
  } else if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_node* child;
    wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
      scene_node_update_surface_opacity(child);
    }
  }
}

bool wlr_scene_node_set_surface_opacity(struct wlr_scene_node* node, float multiplier) {
  assert(multiplier >= 0.0f && multiplier <= 1.0f);
  struct surface_opacity* opacity = surface_opacity_get(node);
  if (opacity != NULL && opacity->multiplier == multiplier) {
    return true;
  }
  if (opacity == NULL) {
    opacity = calloc(1, sizeof(*opacity));
    if (opacity == NULL) {
      return false;
    }
    wlr_addon_init(&opacity->addon, &node->addons, &surface_opacity_impl, &surface_opacity_impl);
  }
  opacity->multiplier = multiplier;
  scene_node_update_surface_opacity(node);
  return true;
}

struct surface_color_resolver {
  struct wlr_addon addon;
  wlr_scene_surface_color_resolver_func_t resolve;
  void* data;
};

static void surface_color_resolver_destroy(struct wlr_addon* addon) {
  struct surface_color_resolver* resolver = wl_container_of(addon, resolver, addon);
  wlr_addon_finish(addon);
  free(resolver);
}

static const struct wlr_addon_interface surface_color_resolver_impl = {
    .name = "scene_surface_color_resolver",
    .destroy = surface_color_resolver_destroy,
};

static struct surface_color_resolver* surface_color_resolver_get(struct wlr_scene* scene) {
  struct wlr_addon* addon =
      wlr_addon_find(&scene->tree.node.addons, &surface_color_resolver_impl, &surface_color_resolver_impl);
  if (addon == NULL) {
    return NULL;
  }
  struct surface_color_resolver* resolver = wl_container_of(addon, resolver, addon);
  return resolver;
}

bool wlr_scene_set_surface_color_resolver(
    struct wlr_scene* scene, wlr_scene_surface_color_resolver_func_t resolve, void* data
) {
  struct surface_color_resolver* resolver = surface_color_resolver_get(scene);
  if (resolve == NULL) {
    if (resolver != NULL) {
      surface_color_resolver_destroy(&resolver->addon);
    }
    return true;
  }
  if (resolver == NULL) {
    resolver = calloc(1, sizeof(*resolver));
    if (resolver == NULL) {
      return false;
    }
    wlr_addon_init(
        &resolver->addon, &scene->tree.node.addons, &surface_color_resolver_impl, &surface_color_resolver_impl
    );
  }
  resolver->resolve = resolve;
  resolver->data = data;
  return true;
}

void wlr_scene_surface_update_color(struct wlr_scene_surface* scene_surface) {
  struct wlr_scene_surface_color_state state = {
      .transfer_function = 0,
      .primaries = WLR_COLOR_NAMED_PRIMARIES_SRGB,
      .luminance_multiplier = 1.0f,
  };
  const struct wlr_image_description_v1_data* description =
      wlr_surface_get_image_description_v1_data(scene_surface->surface);
  if (description != NULL) {
    state.transfer_function = wlr_color_manager_v1_transfer_function_to_wlr(description->tf_named);
    state.primaries = wlr_color_manager_v1_primaries_to_wlr(description->primaries_named);
  }

  struct wlr_scene* scene = scene_node_get_root(&scene_surface->buffer->node);
  struct surface_color_resolver* resolver = surface_color_resolver_get(scene);
  if (resolver != NULL) {
    resolver->resolve(scene_surface->surface, &state, resolver->data);
  }
  wlr_scene_buffer_set_transfer_function(scene_surface->buffer, state.transfer_function);
  wlr_scene_buffer_set_transfer_function_power(scene_surface->buffer, state.transfer_function_power);
  wlr_scene_buffer_set_decode_transform(scene_surface->buffer, state.decode_transform);
  wlr_scene_buffer_set_primaries(scene_surface->buffer, state.primaries);
  wlr_scene_buffer_set_custom_primaries(scene_surface->buffer, state.custom_primaries);
  wlr_scene_buffer_set_luminances(scene_surface->buffer, &state.luminances, state.absolute_luminance);
  wlr_scene_buffer_set_luminance_multiplier(scene_surface->buffer, state.luminance_multiplier);
}

static void surface_reconfigure(struct wlr_scene_surface* scene_surface) {
  struct wlr_scene_buffer* scene_buffer = scene_surface->buffer;
  struct wlr_surface* surface = scene_surface->surface;
  struct wlr_surface_state* state = &surface->current;

  struct wlr_fbox src_box;
  wlr_surface_get_buffer_source_box(surface, &src_box);

  pixman_region32_t opaque;
  pixman_region32_init(&opaque);
  pixman_region32_copy(&opaque, &surface->opaque_region);

  int width = state->width;
  int height = state->height;
  double scale = scene_surface->scale;

  if (!wlr_box_empty(&scene_surface->clip)) {
    // The clip is in scene units, the surface state in surface-local units.
    struct wlr_box clip = {
        .x = (int)round(scene_surface->clip.x * scale),
        .y = (int)round(scene_surface->clip.y * scale),
        .width = (int)round(scene_surface->clip.width * scale),
        .height = (int)round(scene_surface->clip.height * scale),
    };

    int buffer_width = state->buffer_width;
    int buffer_height = state->buffer_height;
    width = min(clip.width, width - clip.x);
    height = min(clip.height, height - clip.y);

    wlr_fbox_transform(&src_box, &src_box, state->transform, buffer_width, buffer_height);
    wlr_output_transform_coords(state->transform, &buffer_width, &buffer_height);

    src_box.x += (double)(clip.x * src_box.width) / state->width;
    src_box.y += (double)(clip.y * src_box.height) / state->height;
    src_box.width *= (double)width / state->width;
    src_box.height *= (double)height / state->height;

    wlr_fbox_transform(&src_box, &src_box, wlr_output_transform_invert(state->transform), buffer_width, buffer_height);

    pixman_region32_translate(&opaque, -clip.x, -clip.y);
    // A shrunk subsurface can push width or height negative; the empty
    // check below drops the buffer, so keep pixman off the invalid rect.
    if (width > 0 && height > 0) {
      pixman_region32_intersect_rect(&opaque, &opaque, 0, 0, width, height);
    }
  }

  if (width <= 0 || height <= 0) {
    wlr_scene_buffer_set_buffer(scene_buffer, NULL);
    pixman_region32_fini(&opaque);
    return;
  }

  enum wlr_color_encoding color_encoding = WLR_COLOR_ENCODING_NONE;
  enum wlr_color_range color_range = WLR_COLOR_RANGE_NONE;
  const struct wlr_color_representation_v1_surface_state* color_repr =
      wlr_color_representation_v1_get_surface_state(surface);
  if (color_repr != NULL) {
    if (color_repr->coefficients != 0) {
      color_encoding = wlr_color_representation_v1_color_encoding_to_wlr(color_repr->coefficients);
    }
    if (color_repr->range != 0) {
      color_range = wlr_color_representation_v1_color_range_to_wlr(color_repr->range);
    }
  }

  int dest_width = width;
  int dest_height = height;
  if (scale != 1.0) {
    dest_width = max(1, (int)round(width / scale));
    dest_height = max(1, (int)round(height / scale));
    pixman_region32_t scaled;
    pixman_region32_init(&scaled);
    wlr_region_scale(&scaled, &opaque, (float)(1.0 / scale));
    pixman_region32_fini(&opaque);
    opaque = scaled;
  }

  // A popup can paint its own outline up to the last pixel of a fractional
  // viewport. Keep that whole raster for sampling and damage. An interior
  // crop still has to exclude the client's margins.
  scene_buffer->independent_size = state->viewport.has_src
      && wlr_box_empty(&scene_surface->clip)
      && src_box.x == 0
      && src_box.y == 0
      && src_box.width >= 1
      && src_box.height >= 1
      && ceil(src_box.width) == state->buffer_width
      && ceil(src_box.height) == state->buffer_height
      && (src_box.width != state->buffer_width || src_box.height != state->buffer_height)
      && wlr_xdg_popup_try_from_wlr_surface(surface) != NULL;
  if (scene_buffer->independent_size) {
    src_box.width = round(src_box.width);
    src_box.height = round(src_box.height);
  }

  wlr_scene_buffer_set_opaque_region(scene_buffer, &opaque);
  wlr_scene_buffer_set_source_box(scene_buffer, &src_box);
  wlr_scene_buffer_set_dest_size(scene_buffer, dest_width, dest_height);
  wlr_scene_buffer_set_transform(scene_buffer, state->transform);
  surface_update_opacity(scene_surface);
  wlr_scene_surface_update_color(scene_surface);
  wlr_scene_buffer_set_color_encoding(scene_buffer, color_encoding);
  wlr_scene_buffer_set_color_range(scene_buffer, color_range);

  scene_buffer_unmark_client_buffer(scene_buffer);

  if (surface->buffer) {
    // If we've cached the buffer's single-pixel buffer color
    // then any in-place updates to the texture wouldn't be
    // reflected in rendering. So only allow in-place texture
    // updates if it's not a single pixel buffer.  Note that we
    // can't use the cached scene_buffer->is_single_pixel_buffer
    // because that's only set later on.
    bool is_single_pixel_buffer = false;
    if (surface->buffer->source != NULL) {
      struct wlr_single_pixel_buffer_v1* spb = wlr_single_pixel_buffer_v1_try_from_buffer(surface->buffer->source);
      is_single_pixel_buffer = spb != NULL;
    }
    if (!is_single_pixel_buffer) {
      client_buffer_mark_next_can_damage(surface->buffer);
    }

    struct wlr_linux_drm_syncobj_surface_v1_state* syncobj_surface_state =
        wlr_linux_drm_syncobj_v1_get_surface_state(surface);

    struct wlr_scene_buffer_set_buffer_options options = {
        .damage = &surface->buffer_damage,
    };
    if (syncobj_surface_state != NULL) {
      options.wait_timeline = syncobj_surface_state->acquire_timeline;
      options.wait_point = syncobj_surface_state->acquire_point;
    }
    wlr_scene_buffer_set_buffer_with_options(scene_buffer, &surface->buffer->base, &options);
  } else {
    wlr_scene_buffer_set_buffer(scene_buffer, NULL);
  }

  pixman_region32_fini(&opaque);
}

static void handle_scene_surface_surface_commit(struct wl_listener* listener, void* data) {
  struct wlr_scene_surface* surface = wl_container_of(listener, surface, surface_commit);
  struct wlr_scene_buffer* scene_buffer = surface->buffer;

  surface_reconfigure(surface);
  // The input region decides what the pointer hits without changing a pixel.
  if (surface->surface->current.committed & WLR_SURFACE_STATE_INPUT_REGION) {
    scene_node_note_input(&scene_buffer->node);
  }

  // If the surface has requested a frame done event, honour that. The
  // frame_callback_list will be populated in this case. We should only
  // schedule the frame however if the node is enabled and there is an
  // output intersecting, otherwise the frame done events would never reach
  // the surface anyway.
  int lx, ly;
  bool enabled = wlr_scene_node_coords(&scene_buffer->node, &lx, &ly);
  struct wlr_output* output = get_surface_frame_pacing_output(surface->surface);
  if (!wl_list_empty(&surface->surface->current.frame_callback_list) && output && enabled) {
    wlr_output_schedule_frame(output);
  }
  if (!wl_list_empty(&surface->surface->current.frame_callback_list) && enabled) {
    struct wlr_scene_output* capture_output;
    wl_list_for_each(capture_output, &scene_node_get_root(&scene_buffer->node)->outputs, link) {
      if (umbrielfx_scene_buffer_captured(scene_buffer, capture_output)) {
        wlr_output_schedule_frame(capture_output->output);
      }
    }
  }
}

static bool scene_buffer_point_accepts_input(struct wlr_scene_buffer* scene_buffer, double* sx, double* sy) {
  struct wlr_scene_surface* scene_surface = wlr_scene_surface_try_from_buffer(scene_buffer);

  // The hit test works in scene units; the client expects surface-local ones.
  *sx = (*sx + scene_surface->clip.x) * scene_surface->scale;
  *sy = (*sy + scene_surface->clip.y) * scene_surface->scale;

  return wlr_surface_point_accepts_input(scene_surface->surface, *sx, *sy);
}

static void surface_addon_destroy(struct wlr_addon* addon) {
  struct wlr_scene_surface* surface = wl_container_of(addon, surface, addon);

  scene_buffer_unmark_client_buffer(surface->buffer);

  wlr_addon_finish(&surface->addon);

  wl_list_remove(&surface->outputs_update.link);
  wl_list_remove(&surface->output_sample.link);
  wl_list_remove(&surface->frame_done.link);
  wl_list_remove(&surface->surface_destroy.link);
  wl_list_remove(&surface->surface_commit.link);

  free(surface);
}

static const struct wlr_addon_interface surface_addon_impl = {
    .name = "wlr_scene_surface",
    .destroy = surface_addon_destroy,
};

struct surface_buffer_source_state {
  struct wlr_buffer* buffer;
  bool buffer_committed;
};

struct surface_buffer_source {
  struct wlr_addon addon;
  struct wlr_surface_synced synced;
  struct surface_buffer_source_state pending;
  struct surface_buffer_source_state current;
  struct wl_listener client_commit;
};

struct latest_client_buffer_source {
  struct wlr_addon addon;
  struct wlr_buffer* buffer;
};

static void latest_client_buffer_source_destroy(struct wlr_addon* addon) {
  struct latest_client_buffer_source* source = wl_container_of(addon, source, addon);
  wlr_buffer_unlock(source->buffer);
  wlr_addon_finish(&source->addon);
  free(source);
}

static const struct wlr_addon_interface latest_client_buffer_source_impl = {
    .name = "umbrielfx.latest_client_buffer_source",
    .destroy = latest_client_buffer_source_destroy,
};

static void client_buffer_set_latest_source(struct wlr_buffer* buffer, struct wlr_buffer* source_buffer) {
  if (buffer == NULL || source_buffer == NULL) {
    return;
  }

  struct wlr_addon* addon = wlr_addon_find(&buffer->addons, NULL, &latest_client_buffer_source_impl);
  struct latest_client_buffer_source* source = addon != NULL ? wl_container_of(addon, source, addon) : NULL;
  if (source == NULL) {
    source = calloc(1, sizeof(*source));
    if (source == NULL) {
      return;
    }
    source->buffer = wlr_buffer_lock(source_buffer);
    wlr_addon_init(&source->addon, &buffer->addons, NULL, &latest_client_buffer_source_impl);
    return;
  }

  if (source->buffer == source_buffer) {
    return;
  }
  wlr_buffer_unlock(source->buffer);
  source->buffer = wlr_buffer_lock(source_buffer);
}

struct wlr_buffer* scene_client_buffer_source(struct wlr_buffer* buffer) {
  if (buffer == NULL) {
    return NULL;
  }
  struct wlr_addon* addon = wlr_addon_find(&buffer->addons, NULL, &latest_client_buffer_source_impl);
  struct latest_client_buffer_source* source = addon != NULL ? wl_container_of(addon, source, addon) : NULL;
  return source != NULL ? source->buffer : NULL;
}

static void surface_buffer_source_state_finish(void* data) {
  struct surface_buffer_source_state* state = data;
  wlr_buffer_unlock(state->buffer);
  state->buffer = NULL;
  state->buffer_committed = false;
}

static void surface_buffer_source_state_move(void* destination, void* source) {
  struct surface_buffer_source_state* dst = destination;
  struct surface_buffer_source_state* src = source;
  if (!src->buffer_committed) {
    return;
  }

  wlr_buffer_unlock(dst->buffer);
  dst->buffer = src->buffer;
  dst->buffer_committed = true;
  src->buffer = NULL;
  src->buffer_committed = false;
}

static void surface_buffer_source_synced_commit(struct wlr_surface_synced* synced) {
  struct surface_buffer_source* source = wl_container_of(synced, source, synced);
  struct wlr_surface* surface = synced->surface;
  if (surface->buffer == NULL) {
    return;
  }

  const struct surface_buffer_source_state* current = wlr_surface_synced_get_state(synced, &surface->current);
  client_buffer_set_latest_source(&surface->buffer->base, current->buffer);
}

static const struct wlr_surface_synced_impl surface_buffer_source_synced_impl = {
    .state_size = sizeof(struct surface_buffer_source_state),
    .finish_state = surface_buffer_source_state_finish,
    .move_state = surface_buffer_source_state_move,
    .commit = surface_buffer_source_synced_commit,
};

static void surface_buffer_source_destroy(struct wlr_addon* addon) {
  struct surface_buffer_source* source = wl_container_of(addon, source, addon);
  wl_list_remove(&source->client_commit.link);
  wlr_surface_synced_finish(&source->synced);
  wlr_addon_finish(&source->addon);
  free(source);
}

static const struct wlr_addon_interface surface_buffer_source_impl = {
    .name = "umbrielfx.surface_buffer_source",
    .destroy = surface_buffer_source_destroy,
};

static void surface_buffer_source_handle_client_commit(struct wl_listener* listener, void* data) {
  struct surface_buffer_source* source = wl_container_of(listener, source, client_commit);
  struct wlr_surface* surface = source->synced.surface;
  struct surface_buffer_source_state* pending = wlr_surface_synced_get_state(&source->synced, &surface->pending);

  wlr_buffer_unlock(pending->buffer);
  pending->buffer = NULL;
  pending->buffer_committed = (surface->pending.committed & WLR_SURFACE_STATE_BUFFER) != 0;
  if (pending->buffer_committed && surface->pending.buffer != NULL) {
    pending->buffer = wlr_buffer_lock(surface->pending.buffer);
  }
}

static void ensure_surface_buffer_source(struct wlr_surface* surface) {
  if (wlr_addon_find(&surface->addons, NULL, &surface_buffer_source_impl) != NULL) {
    return;
  }

  struct surface_buffer_source* source = calloc(1, sizeof(*source));
  if (source == NULL) {
    return;
  }
  if (!wlr_surface_synced_init(
          &source->synced, surface, &surface_buffer_source_synced_impl, &source->pending, &source->current
      )) {
    free(source);
    return;
  }

  source->client_commit.notify = surface_buffer_source_handle_client_commit;
  wl_signal_add(&surface->events.client_commit, &source->client_commit);
  wlr_addon_init(&source->addon, &surface->addons, NULL, &surface_buffer_source_impl);

  if (surface->buffer != NULL && surface->buffer->source != NULL) {
    source->current.buffer = wlr_buffer_lock(surface->buffer->source);
    source->current.buffer_committed = true;
    client_buffer_set_latest_source(&surface->buffer->base, source->current.buffer);
  }
}

struct wlr_scene_surface* wlr_scene_surface_try_from_buffer(struct wlr_scene_buffer* scene_buffer) {
  struct wlr_addon* addon = wlr_addon_find(&scene_buffer->node.addons, scene_buffer, &surface_addon_impl);
  if (!addon) {
    return NULL;
  }

  struct wlr_scene_surface* surface = wl_container_of(addon, surface, addon);
  return surface;
}

struct wlr_scene_surface* wlr_scene_surface_create(struct wlr_scene_tree* parent, struct wlr_surface* wlr_surface) {
  struct wlr_scene_surface* surface = calloc(1, sizeof(*surface));
  if (surface == NULL) {
    return NULL;
  }

  struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_create(parent, NULL);
  if (!scene_buffer) {
    free(surface);
    return NULL;
  }

  surface->buffer = scene_buffer;
  surface->surface = wlr_surface;
  surface->scale = 1.0;
  scene_buffer->point_accepts_input = scene_buffer_point_accepts_input;
  ensure_surface_buffer_source(wlr_surface);

  surface->outputs_update.notify = handle_scene_buffer_outputs_update;
  wl_signal_add(&scene_buffer->events.outputs_update, &surface->outputs_update);

  surface->output_sample.notify = handle_scene_buffer_output_sample;
  wl_signal_add(&scene_buffer->events.output_sample, &surface->output_sample);

  surface->frame_done.notify = handle_scene_buffer_frame_done;
  wl_signal_add(&scene_buffer->events.frame_done, &surface->frame_done);

  surface->surface_destroy.notify = scene_surface_handle_surface_destroy;
  wl_signal_add(&wlr_surface->events.destroy, &surface->surface_destroy);

  surface->surface_commit.notify = handle_scene_surface_surface_commit;
  wl_signal_add(&wlr_surface->events.commit, &surface->surface_commit);

  wlr_addon_init(&surface->addon, &scene_buffer->node.addons, scene_buffer, &surface_addon_impl);

  surface_reconfigure(surface);

  return surface;
}

void scene_surface_set_clip(struct wlr_scene_surface* surface, struct wlr_box* clip) {
  if (wlr_box_equal(clip, &surface->clip)) {
    return;
  }

  if (clip) {
    surface->clip = *clip;
  } else {
    surface->clip = (struct wlr_box){0};
  }

  surface_reconfigure(surface);
}

void scene_surface_set_scale(struct wlr_scene_surface* surface, double scale) {
  assert(scale > 0);
  if (surface->scale == scale) {
    return;
  }
  surface->scale = scale;
  surface_reconfigure(surface);
}

void wlr_scene_surface_get_size(const struct wlr_scene_surface* surface, int* width, int* height) {
  const struct wlr_surface_state* state = &surface->surface->current;
  if (surface->scale == 1.0) {
    *width = state->width;
    *height = state->height;
    return;
  }
  *width = (int)round(state->width / surface->scale);
  *height = (int)round(state->height / surface->scale);
}

void wlr_scene_surface_get_clip(const struct wlr_scene_surface* surface, struct wlr_box* clip) {
  *clip = surface->clip;
}
