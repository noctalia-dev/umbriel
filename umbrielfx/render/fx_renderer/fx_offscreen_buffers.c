#include "umbrielfx/render/fx_renderer/fx_offscreen_buffers.h"

#include "render/egl.h"
#include "render/fx_renderer/fx_renderer.h"
#include "umbrielfx/render/fx_renderer/fx_renderer.h"

#include <stdlib.h>
#include <string.h>
#include <wlr/types/wlr_output.h>
#include <wlr/util/addon.h>
#include <wlr/util/log.h>

struct output_sdr_transfer {
  struct wlr_addon addon;
  enum wlr_color_transfer_function transfer_function;
};

static void output_sdr_transfer_destroy(struct wlr_addon* addon) {
  struct output_sdr_transfer* state = wl_container_of(addon, state, addon);
  wlr_addon_finish(addon);
  free(state);
}

static const struct wlr_addon_interface output_sdr_transfer_impl = {
    .name = "umbrielfx_output_sdr_transfer",
    .destroy = output_sdr_transfer_destroy,
};

enum wlr_color_transfer_function fx_output_get_sdr_transfer_function(struct wlr_output* output) {
  struct wlr_addon* addon = wlr_addon_find(&output->addons, output, &output_sdr_transfer_impl);
  if (addon == NULL) {
    return WLR_COLOR_TRANSFER_FUNCTION_GAMMA22;
  }
  struct output_sdr_transfer* state = wl_container_of(addon, state, addon);
  return state->transfer_function;
}

bool fx_output_set_sdr_transfer_function(
    struct wlr_output* output, enum wlr_color_transfer_function transfer_function
) {
  if (transfer_function != WLR_COLOR_TRANSFER_FUNCTION_GAMMA22
      && transfer_function != WLR_COLOR_TRANSFER_FUNCTION_SRGB) {
    return false;
  }
  struct wlr_addon* addon = wlr_addon_find(&output->addons, output, &output_sdr_transfer_impl);
  if (addon == NULL && transfer_function == WLR_COLOR_TRANSFER_FUNCTION_GAMMA22) {
    return true;
  }
  struct output_sdr_transfer* state;
  if (addon != NULL) {
    state = wl_container_of(addon, state, addon);
  } else {
    state = calloc(1, sizeof(*state));
    if (state == NULL) {
      return false;
    }
    wlr_addon_init(&state->addon, &output->addons, output, &output_sdr_transfer_impl);
  }
  state->transfer_function = transfer_function;
  return true;
}

static void drop_framebuffer(struct fx_framebuffer** buffer) {
  if (*buffer == NULL) {
    return;
  }
  if ((*buffer)->buffer != NULL) {
    wlr_buffer_drop((*buffer)->buffer);
  } else {
    fx_framebuffer_destroy(*buffer);
  }
  *buffer = NULL;
}

struct fx_framebuffer*
fx_scratch_acquire(struct fx_offscreen_buffers* fbos, int width, int height, uint32_t drm_format) {
  if (fbos == NULL || fbos->allocator == NULL || width <= 0 || height <= 0) {
    return NULL;
  }

  struct fx_scratch_pool* pool = &fbos->scratch;
  for (size_t i = 0; i < pool->count; i++) {
    struct fx_scratch_entry* entry = &pool->entries[i];
    if (!entry->in_use
        && entry->fb != NULL
        && entry->width == width
        && entry->height == height
        && entry->drm_format == drm_format) {
      entry->in_use = true;
      entry->idle_frames = 0;
      return entry->fb;
    }
  }

  struct fx_framebuffer* fb = NULL;
  bool failed = false;
  fx_framebuffer_get_or_create_custom(fbos->renderer, fbos->allocator, width, height, drm_format, &fb, &failed);
  if (failed || fb == NULL) {
    return NULL;
  }

  if (pool->count == pool->capacity) {
    size_t new_cap = pool->capacity == 0 ? 8 : pool->capacity * 2;
    struct fx_scratch_entry* next = realloc(pool->entries, new_cap * sizeof(*next));
    if (next == NULL) {
      drop_framebuffer(&fb);
      return NULL;
    }
    pool->entries = next;
    pool->capacity = new_cap;
  }

  pool->entries[pool->count++] = (struct fx_scratch_entry){
      .fb = fb,
      .width = width,
      .height = height,
      .drm_format = drm_format,
      .in_use = true,
      .idle_frames = 0,
  };
  return fb;
}

void fx_scratch_release(struct fx_offscreen_buffers* fbos, struct fx_framebuffer* fb) {
  if (fbos == NULL || fb == NULL) {
    return;
  }
  struct fx_scratch_pool* pool = &fbos->scratch;
  for (size_t i = 0; i < pool->count; i++) {
    if (pool->entries[i].fb == fb) {
      pool->entries[i].in_use = false;
      return;
    }
  }
}

static void drop_live_blur_level(struct fx_offscreen_buffers* fbos) {
  drop_framebuffer(&fbos->live_blur_level);
  fbos->live_blur_generation++;
  fbos->live_blur_idle_frames = 0;
  fbos->live_blur_used = false;
}

// The kept live blur level ages like the working set: a frame that used it
// holds it like a lease, and a pause in the live blur does not drop it. Like
// scratch_retire, idle cleanup checks its age without counting another frame.
static void live_blur_retire(struct fx_offscreen_buffers* fbos, uint32_t max_idle_frames, bool age) {
  if (fbos->live_blur_level == NULL) {
    return;
  }
  if (fbos->live_blur_used) {
    if (age) {
      fbos->live_blur_idle_frames = 0;
      fbos->live_blur_used = false;
    }
    return;
  }
  const uint32_t kept_set_limit = max_idle_frames > FX_SCRATCH_WORKING_SET_IDLE_FRAME_LIMIT
      ? max_idle_frames
      : FX_SCRATCH_WORKING_SET_IDLE_FRAME_LIMIT;
  if (age && fbos->live_blur_idle_frames < UINT32_MAX) {
    fbos->live_blur_idle_frames++;
  }
  if (fbos->live_blur_idle_frames > kept_set_limit) {
    drop_live_blur_level(fbos);
  }
}

static void scratch_retire(struct fx_scratch_pool* pool, uint32_t max_idle_frames, bool age) {
  const uint32_t kept_set_limit = max_idle_frames > FX_SCRATCH_WORKING_SET_IDLE_FRAME_LIMIT
      ? max_idle_frames
      : FX_SCRATCH_WORKING_SET_IDLE_FRAME_LIMIT;
  uint64_t peak_left = 0;
  size_t out = 0;
  for (size_t i = 0; i < pool->count; i++) {
    struct fx_scratch_entry entry = pool->entries[i];
    // Frame end counts the release frame as age one. Idle cleanup must not count it twice.
    if (age && !entry.in_use && entry.idle_frames < UINT32_MAX) {
      entry.idle_frames++;
    }
    const bool kept_set = entry.working_set || entry.peak_set;
    if (!entry.in_use && entry.idle_frames > (kept_set ? kept_set_limit : max_idle_frames)) {
      drop_framebuffer(&entry.fb);
      continue;
    }
    peak_left += entry.peak_set ? fx_framebuffer_bytes(entry.fb) : 0;
    pool->entries[out++] = entry;
  }
  pool->count = out;
  // A partly retired peak set only holds back frames as large as what is left of it.
  pool->peak_bytes = peak_left;
}

void fx_renderer_retire_output_scratch(struct wlr_output* output) {
  struct fx_offscreen_buffers* fbos = fx_offscreen_buffers_lookup(output);
  if (fbos != NULL) {
    scratch_retire(&fbos->scratch, FX_SCRATCH_IDLE_FRAME_LIMIT, false);
    live_blur_retire(fbos, FX_SCRATCH_IDLE_FRAME_LIMIT, false);
  }
}

void fx_scratch_end_frame(struct fx_offscreen_buffers* fbos, uint32_t max_idle_frames) {
  if (fbos == NULL) {
    return;
  }

  struct fx_scratch_pool* pool = &fbos->scratch;
  // Leases are released before end_frame runs, so a buffer used this frame
  // still has idle_frames == 0 here.
  bool leased = false;
  uint64_t leased_bytes = 0;
  for (size_t i = 0; i < pool->count; i++) {
    if (pool->entries[i].in_use || pool->entries[i].idle_frames == 0) {
      leased = true;
      leased_bytes += fx_framebuffer_bytes(pool->entries[i].fb);
    }
  }
  if (leased) {
    // A frame leasing at least as much as the peak set becomes the new peak set.
    const bool peak = leased_bytes >= pool->peak_bytes;
    for (size_t i = 0; i < pool->count; i++) {
      const bool used = pool->entries[i].in_use || pool->entries[i].idle_frames == 0;
      pool->entries[i].working_set = used;
      if (peak) {
        pool->entries[i].peak_set = used;
      }
    }
    if (peak) {
      pool->peak_bytes = leased_bytes;
    }
  }
  scratch_retire(pool, max_idle_frames, true);
  live_blur_retire(fbos, max_idle_frames, true);

  // Only buffers outside the working and peak sets and beyond the original
  // two-frame grace period count toward this budget, even when age-based
  // eviction is deferred; the oldest go first. Never evict a live lease or
  // those sets: a blur chain on a large output exceeds the budget on its own
  // (at 5120x2160 in FP16 the full-size buffer is 84 MiB).
  uint64_t idle_bytes = 0;
  for (size_t i = 0; i < pool->count; i++) {
    const struct fx_scratch_entry* entry = &pool->entries[i];
    if (!entry->in_use
        && !entry->working_set
        && !entry->peak_set
        && entry->idle_frames > FX_OFFSCREEN_IDLE_FRAME_LIMIT) {
      idle_bytes += fx_framebuffer_bytes(entry->fb);
    }
  }
  while (idle_bytes > FX_SCRATCH_IDLE_BUDGET_BYTES) {
    size_t oldest = SIZE_MAX;
    for (size_t i = 0; i < pool->count; i++) {
      const struct fx_scratch_entry* entry = &pool->entries[i];
      if (!entry->in_use
          && !entry->working_set
          && !entry->peak_set
          && entry->idle_frames > FX_OFFSCREEN_IDLE_FRAME_LIMIT
          && (oldest == SIZE_MAX || entry->idle_frames > pool->entries[oldest].idle_frames)) {
        oldest = i;
      }
    }
    if (oldest == SIZE_MAX) {
      break;
    }
    idle_bytes -= fx_framebuffer_bytes(pool->entries[oldest].fb);
    drop_framebuffer(&pool->entries[oldest].fb);
    pool->entries[oldest] = pool->entries[--pool->count];
  }
}

static void fx_scratch_clear(struct fx_offscreen_buffers* fbos) {
  if (fbos == NULL) {
    return;
  }
  struct fx_scratch_pool* pool = &fbos->scratch;
  for (size_t i = 0; i < pool->count; i++) {
    drop_framebuffer(&pool->entries[i].fb);
  }
  free(pool->entries);
  pool->entries = NULL;
  pool->count = 0;
  pool->capacity = 0;
}

bool fx_offscreen_buffers_age_optimized_blur(
    struct fx_offscreen_buffers* fbos, bool used_blur, bool used_no_blur, uint32_t max_idle_frames
) {
  if (fbos == NULL) {
    return false;
  }

  if (used_no_blur) {
    fbos->optimized_no_blur_idle_frames = 0;
  } else if (fbos->optimized_no_blur_buffer != NULL) {
    fbos->optimized_no_blur_idle_frames++;
    if (fbos->optimized_no_blur_idle_frames >= max_idle_frames) {
      drop_framebuffer(&fbos->optimized_no_blur_buffer);
      fbos->optimized_no_blur_idle_frames = 0;
    }
  }

  if (used_blur) {
    fbos->optimized_blur_idle_frames = 0;
    return false;
  }

  if (fbos->optimized_blur_buffer != NULL || fbos->optimized_blur_valid) {
    fbos->optimized_blur_idle_frames++;
    if (fbos->optimized_blur_idle_frames >= max_idle_frames) {
      drop_framebuffer(&fbos->optimized_blur_buffer);
      drop_framebuffer(&fbos->optimized_no_blur_buffer);
      fbos->optimized_blur_valid = false;
      fbos->optimized_blur_source_width = 0;
      fbos->optimized_blur_source_height = 0;
      fbos->optimized_blur_idle_frames = 0;
      fbos->optimized_no_blur_idle_frames = 0;
      return true;
    }
  }

  return false;
}

void fx_offscreen_buffers_use_live_blur(struct fx_offscreen_buffers* fbos) {
  if (fbos != NULL && fbos->live_blur_level != NULL) {
    fbos->live_blur_used = true;
  }
}

static void clear_effect_buffers(struct fx_offscreen_buffers* fbos) {
  fbos->sdr_composition_valid = false;
  drop_framebuffer(&fbos->sdr_composition_buffer);
  fx_scratch_clear(fbos);
  drop_framebuffer(&fbos->optimized_blur_buffer);
  drop_framebuffer(&fbos->optimized_no_blur_buffer);
  fbos->optimized_blur_valid = false;
  fbos->optimized_blur_source_width = 0;
  fbos->optimized_blur_source_height = 0;
  fbos->optimized_blur_idle_frames = 0;
  fbos->optimized_no_blur_idle_frames = 0;
  drop_live_blur_level(fbos);
}

static void addon_handle_destroy(struct wlr_addon* addon) {
  struct fx_offscreen_buffers* fbos = wl_container_of(addon, fbos, addon);

  struct fx_framebuffer* buffer;
  wl_list_for_each(buffer, &fbos->renderer->buffers, link) {
    if (buffer->output_buffers == fbos) {
      buffer->output_buffers = NULL;
      buffer->capture_sdr = false;
    }
  }

  if (fbos->audio_texture != 0) {
    struct wlr_egl_context previous;
    if (wlr_egl_make_current(fbos->renderer->egl, &previous)) {
      glDeleteTextures(1, &fbos->audio_texture);
      wlr_egl_restore_context(&previous);
    }
  }
  clear_effect_buffers(fbos);
  drop_framebuffer(&fbos->sdr_capture_buffer);
  drop_framebuffer(&fbos->blend_buffer);

  wl_list_remove(&fbos->link);
  wlr_addon_finish(&fbos->addon);
  free(fbos);
}

static const struct wlr_addon_interface fbos_addon_impl = {
    .name = "fx_offscreen_buffers",
    .destroy = addon_handle_destroy,
};

static bool fx_offscreen_buffers_assign(struct wlr_output* output, struct fx_offscreen_buffers* fbos) {
  wlr_addon_init(&fbos->addon, &output->addons, output, &fbos_addon_impl);
  return true;
}

void fx_offscreen_buffers_destroy(struct fx_offscreen_buffers* fbos) { addon_handle_destroy(&fbos->addon); }

void fx_renderer_clear_output_effect_buffers(struct wlr_output* output) {
  if (output == NULL) {
    return;
  }

  struct wlr_addon* addon = wlr_addon_find(&output->addons, output, &fbos_addon_impl);
  if (addon == NULL) {
    return;
  }

  struct fx_offscreen_buffers* fbos = wl_container_of(addon, fbos, addon);
  clear_effect_buffers(fbos);
}

void fx_offscreen_buffers_invalidate_blend(struct wlr_output* output) {
  if (output == NULL) {
    return;
  }

  struct wlr_addon* addon = wlr_addon_find(&output->addons, output, &fbos_addon_impl);
  if (addon == NULL) {
    return;
  }

  struct fx_offscreen_buffers* fbos = wl_container_of(addon, fbos, addon);
  fbos->blend_valid = false;
  fbos->sdr_composition_valid = false;
  fbos->sdr_capture_generation = 0;
}

struct fx_offscreen_buffers* fx_offscreen_buffers_lookup(struct wlr_output* output) {
  if (output == NULL) {
    return NULL;
  }
  struct wlr_addon* addon = wlr_addon_find(&output->addons, output, &fbos_addon_impl);
  if (addon == NULL) {
    return NULL;
  }
  return wl_container_of(addon, (struct fx_offscreen_buffers*)NULL, addon);
}

struct fx_offscreen_buffers* fx_offscreen_buffers_try_get(struct wlr_output* output) {
  struct fx_offscreen_buffers* fbos = NULL;
  if (!output) {
    return NULL;
  }

  struct wlr_addon* addon = wlr_addon_find(&output->addons, output, &fbos_addon_impl);
  if (!addon) {
    goto create_new;
  }

  if (!(fbos = wl_container_of(addon, fbos, addon))) {
    goto create_new;
  }
  return fbos;

create_new:;
  struct fx_renderer* renderer = fx_get_renderer(output->renderer);
  if (!renderer) {
    return NULL;
  }

  fbos = calloc(1, sizeof(*fbos));
  if (!fbos) {
    wlr_log(WLR_ERROR, "Could not allocate a fx_offscreen_buffers");
    return NULL;
  }
  fbos->renderer = renderer;

  if (!fx_offscreen_buffers_assign(output, fbos)) {
    wlr_log(WLR_ERROR, "Could not assign fx_offscreen_buffers to output: '%s'", output->name);
    free(fbos);
    return NULL;
  }
  wl_list_insert(&renderer->offscreen_buffers, &fbos->link);
  return fbos;
}

void fx_renderer_reset_stats_for_test(struct wlr_renderer* wlr_renderer) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  if (renderer == NULL) {
    return;
  }
  memset(&renderer->stats, 0, sizeof(renderer->stats));
}

struct fx_renderer_stats fx_renderer_get_stats_for_test(struct wlr_renderer* wlr_renderer) {
  struct fx_renderer_stats out = {0};
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  if (renderer == NULL) {
    return out;
  }
  out = renderer->stats;
  out.live_scratch_bytes = 0;
  out.live_cache_bytes = 0;
  struct fx_offscreen_buffers* fbos;
  wl_list_for_each(fbos, &renderer->offscreen_buffers, link) {
    for (size_t i = 0; i < fbos->scratch.count; i++) {
      out.live_scratch_bytes += fx_framebuffer_bytes(fbos->scratch.entries[i].fb);
    }
    out.live_cache_bytes += fx_framebuffer_bytes(fbos->optimized_blur_buffer);
    out.live_cache_bytes += fx_framebuffer_bytes(fbos->optimized_no_blur_buffer);
  }
  return out;
}
