#include "types/scene/live_blur_cache.h"

#include "render/fx_renderer/fx_renderer.h"
#include "types/scene/blur_damage.h"
#include "types/scene/effects.h"
#include "types/scene/visibility.h"
#include "types/wlr_scene.h"
#include "umbrielfx/render/fx_renderer/fx_offscreen_buffers.h"
#include "umbrielfx/render/pass.h"
#include "umbrielfx/types/scene/blur.h"
#include "umbrielfx/types/wlr_scene.h"

#include <math.h>
#include <stdlib.h>
#include <wlr/util/log.h>
#include <wlr/util/region.h>

// More live blur nodes on one output than this are drawn without kept levels.
#define LIVE_BLUR_CACHE_MAX_ENTRIES 16
// A node whose backdrop changes on every frame blurs again before any frame composites what it stored. After
// this many such stores in a row it stores only on every ninth blurring draw, until a store is composited.
#define LIVE_BLUR_CACHE_WASTED_STORES 2
#define LIVE_BLUR_CACHE_STORE_PAUSE 8

static int node_depth(const struct wlr_scene_node* node) {
  int depth = 0;
  for (; node->parent != NULL; node = &node->parent->node) {
    depth++;
  }
  return depth;
}

// Whether `node` is `blur` itself or is drawn above it. A tree holding the blur is neither: what it changes may
// lie beneath the blur.
static bool node_drawn_above(struct wlr_scene_node* node, struct wlr_scene_node* blur) {
  if (node == blur) {
    return true;
  }
  int node_level = node_depth(node);
  int blur_level = node_depth(blur);
  for (; node_level > blur_level; node_level--) {
    node = &node->parent->node;
  }
  for (; blur_level > node_level; blur_level--) {
    blur = &blur->parent->node;
  }
  if (node == blur) {
    return false;
  }
  while (node->parent != blur->parent) {
    node = &node->parent->node;
    blur = &blur->parent->node;
  }
  // Siblings draw in list order: later ones on top.
  for (struct wl_list* link = blur->link.next; link != &blur->parent->children; link = link->next) {
    if (link == &node->link) {
      return true;
    }
  }
  return false;
}

static int entry_sample_size(const struct live_blur_cache_entry* entry) {
  struct blur_data blur_data = {.num_passes = entry->num_passes, .radius = entry->radius};
  return blur_data_calc_size(&blur_data);
}

// How far the final upsample reads around a pixel's own level texel: half the radius plus the bilinear taps. A wider
// margin would keep texels blurred from a backdrop the frame did not redraw.
static int live_blur_cache_texel_margin(float radius) { return (int)ceilf(radius / 2.0f + 0.25f); }

static void entry_drop(struct live_blur_cache_entry* entry) { pixman_region32_clear(&entry->valid); }

void scene_live_blur_cache_damage(struct wlr_scene_output* scene_output, const pixman_region32_t* damage) {
  struct scene_live_blur_cache* cache = scene_output->live_blur_cache;
  if (cache == NULL || pixman_region32_empty(damage)) {
    return;
  }
  struct wlr_scene_node* source = scene_output->scene->damage_source;
  pixman_region32_t reach;
  pixman_region32_init(&reach);
  for (size_t i = 0; i < cache->count; i++) {
    struct live_blur_cache_entry* entry = &cache->entries[i];
    if (pixman_region32_empty(&entry->valid)) {
      continue;
    }
    if (source != NULL && node_drawn_above(source, &entry->blur->node)) {
      continue;
    }
    // A changed pixel changes the blur of every pixel whose samples reach it.
    wlr_region_expand(&reach, damage, entry_sample_size(entry));
    pixman_region32_subtract(&entry->valid, &entry->valid, &reach);
  }
  pixman_region32_fini(&reach);
}

static void entry_finish(struct live_blur_cache_entry* entry) { pixman_region32_fini(&entry->valid); }

static void entry_remove(struct scene_live_blur_cache* cache, size_t index) {
  entry_finish(&cache->entries[index]);
  cache->entries[index] = cache->entries[--cache->count];
}

void scene_live_blur_cache_forget(struct wlr_scene* scene, struct wlr_scene_blur* blur) {
  struct wlr_scene_output* scene_output;
  wl_list_for_each(scene_output, &scene->outputs, link) {
    struct scene_live_blur_cache* cache = scene_output->live_blur_cache;
    if (cache == NULL) {
      continue;
    }
    for (size_t i = 0; i < cache->count; i++) {
      if (cache->entries[i].blur == blur) {
        entry_remove(cache, i);
        break;
      }
    }
  }
}

void scene_live_blur_cache_destroy(struct wlr_scene_output* scene_output) {
  struct scene_live_blur_cache* cache = scene_output->live_blur_cache;
  if (cache == NULL) {
    return;
  }
  for (size_t i = 0; i < cache->count; i++) {
    entry_finish(&cache->entries[i]);
  }
  free(cache->entries);
  free(cache);
  scene_output->live_blur_cache = NULL;
}

void scene_live_blur_cache_reset(struct wlr_scene_output* scene_output) {
  struct scene_live_blur_cache* cache = scene_output->live_blur_cache;
  if (cache == NULL) {
    return;
  }
  for (size_t i = 0; i < cache->count; i++) {
    entry_drop(&cache->entries[i]);
  }
}

// The blur's index in the render list, or the list's length when it is not listed.
static int entry_index(const struct render_data* data, const struct wlr_scene_blur* blur) {
  int index = 0;
  while (index < data->entry_count && data->entries[index].node != &blur->node) {
    index++;
  }
  return index;
}

void scene_live_blur_cache_begin_frame(const struct render_data* data) {
  struct scene_live_blur_cache* cache = data->output->live_blur_cache;
  if (cache == NULL) {
    return;
  }
  for (size_t i = cache->count; i-- > 0;) {
    struct live_blur_cache_entry* entry = &cache->entries[i];
    if (entry_index(data, entry->blur) == data->entry_count) {
      entry_remove(cache, i);
      continue;
    }
    entry->reuse = false;
    if (!data->live_blur_cache) {
      entry_drop(entry);
    }
  }
}

static struct live_blur_cache_entry* entry_find(struct scene_live_blur_cache* cache, struct wlr_scene_blur* blur) {
  for (size_t i = 0; cache != NULL && i < cache->count; i++) {
    if (cache->entries[i].blur == blur) {
      return &cache->entries[i];
    }
  }
  return NULL;
}

struct live_blur_cache_entry*
scene_live_blur_cache_reused(const struct render_data* data, struct wlr_scene_blur* blur) {
  struct live_blur_cache_entry* entry = entry_find(data->output->live_blur_cache, blur);
  return entry != NULL && entry->reuse ? entry : NULL;
}

static struct live_blur_cache_entry* entry_add(struct wlr_scene_output* scene_output, struct wlr_scene_blur* blur) {
  struct scene_live_blur_cache* cache = scene_output->live_blur_cache;
  if (cache == NULL) {
    cache = calloc(1, sizeof(*cache));
    if (cache == NULL) {
      return NULL;
    }
    scene_output->live_blur_cache = cache;
  }
  if (cache->count == LIVE_BLUR_CACHE_MAX_ENTRIES) {
    return NULL;
  }
  if (cache->count == cache->capacity) {
    const size_t capacity = cache->capacity == 0 ? 4 : cache->capacity * 2;
    struct live_blur_cache_entry* entries = realloc(cache->entries, capacity * sizeof(*entries));
    if (entries == NULL) {
      return NULL;
    }
    cache->entries = entries;
    cache->capacity = capacity;
  }
  struct live_blur_cache_entry* entry = &cache->entries[cache->count++];
  *entry = (struct live_blur_cache_entry){.blur = blur};
  pixman_region32_init(&entry->valid);
  return entry;
}

// Identifies the render list entries drawn beneath entry `index` whose visible regions come within `reach` buffer
// pixels of its own, in drawing order.
static uint64_t entries_beneath_key(const struct render_data* data, int index, int reach) {
  pixman_region32_t area;
  pixman_region32_init(&area);
  pixman_region32_copy(&area, &data->entries[index].node->visible);
  pixman_region32_translate(&area, -data->output->x, -data->output->y);
  logical_to_buffer_coords(&area, data, false);
  wlr_region_expand(&area, &area, reach);
  pixman_region32_t visible;
  pixman_region32_init(&visible);
  // FNV-1a over the beneath nodes in drawing order.
  uint64_t key = 0xcbf29ce484222325ull;
  for (int i = index + 1; i < data->entry_count; i++) {
    const struct render_list_entry* entry = &data->entries[i];
    pixman_region32_copy(&visible, &entry->node->visible);
    // An effect draws past its node, so it can reach the blur from further away.
    const int expand = data->effects != NULL ? scene_node_effect_expand(entry->node) : 0;
    if (expand > 0) {
      wlr_region_expand(&visible, &visible, expand);
    }
    pixman_region32_translate(&visible, -data->output->x, -data->output->y);
    logical_to_buffer_coords(&visible, data, false);
    pixman_region32_intersect(&visible, &visible, &area);
    if (pixman_region32_not_empty(&visible)) {
      key = (key ^ (uint64_t)(uintptr_t)entry->node) * 0x100000001b3ull;
    }
  }
  pixman_region32_fini(&visible);
  pixman_region32_fini(&area);
  return key;
}

struct live_blur_cache_entry* scene_live_blur_cache_entry(
    const struct render_data* data, struct wlr_scene_blur* blur, const struct blur_data* effective
) {
  if (!data->live_blur_cache || blur->should_only_blur_bottom_layer) {
    return NULL;
  }
  struct wlr_scene_output* scene_output = data->output;
  int x, y;
  if (!wlr_scene_node_coords(&blur->node, &x, &y)) {
    return NULL;
  }
  struct live_blur_cache_entry* entry = entry_find(scene_output->live_blur_cache, blur);
  if (entry == NULL) {
    entry = entry_add(scene_output, blur);
    if (entry == NULL) {
      return NULL;
    }
  }
  const struct wlr_box box = {
      .x = x - scene_output->x,
      .y = y - scene_output->y,
      .width = blur->width,
      .height = blur->height,
  };
  // Which nodes lie beneath the blur within its reach: restacking changes it without damage from beneath.
  const int index = entry_index(data, blur);
  struct blur_data sample = *effective;
  const uint64_t beneath =
      index < data->entry_count ? entries_beneath_key(data, index, blur_data_calc_size(&sample)) : 0;
  if (!wlr_box_equal(&entry->box, &box)
      || entry->beneath != beneath
      || entry->scale != data->scale
      || entry->transform != data->transform
      || entry->trans_width != data->trans_width
      || entry->trans_height != data->trans_height
      || entry->num_passes != effective->num_passes
      || entry->radius != effective->radius) {
    entry->box = box;
    entry->beneath = beneath;
    entry->scale = data->scale;
    entry->transform = data->transform;
    entry->trans_width = data->trans_width;
    entry->trans_height = data->trans_height;
    entry->num_passes = effective->num_passes;
    entry->radius = effective->radius;
    entry->reuse = false;
    entry_drop(entry);
  }
  return entry;
}

// The level texels the final upsample reads for `pixels`, clamped to the level.
static void texels_for_pixels(
    pixman_region32_t* texels, const pixman_region32_t* pixels, float radius, int target_width, int target_height
) {
  const int margin = live_blur_cache_texel_margin(radius);
  const int level_width = (target_width + 1) / 2;
  const int level_height = (target_height + 1) / 2;
  int count = 0;
  const pixman_box32_t* rects = pixman_region32_rectangles(pixels, &count);
  for (int i = 0; i < count; i++) {
    const int x1 = rects[i].x1 / 2 - margin;
    const int y1 = rects[i].y1 / 2 - margin;
    const int x2 = (rects[i].x2 + 1) / 2 + margin;
    const int y2 = (rects[i].y2 + 1) / 2 + margin;
    pixman_region32_union_rect(texels, texels, x1, y1, x2 - x1, y2 - y1);
  }
  pixman_region32_intersect_rect(texels, texels, 0, 0, level_width, level_height);
}

// Whether a render list entry drawn above entry `index` is opaque somewhere in `area` (buffer coordinates).
static bool entries_opaque_above(const struct render_data* data, int index, const pixman_region32_t* area) {
  bool covered = false;
  pixman_region32_t opaque;
  pixman_region32_init(&opaque);
  for (int i = 0; i < index && !covered; i++) {
    const struct render_list_entry* entry = &data->entries[i];
    pixman_region32_clear(&opaque);
    scene_node_opaque_region(data->effects, entry->node, entry->x, entry->y, &opaque);
    pixman_region32_intersect(&opaque, &opaque, &entry->node->visible);
    pixman_region32_translate(&opaque, -data->output->x, -data->output->y);
    logical_to_buffer_coords(&opaque, data, false);
    pixman_region32_intersect(&opaque, &opaque, area);
    covered = pixman_region32_not_empty(&opaque);
  }
  pixman_region32_fini(&opaque);
  return covered;
}

bool scene_live_blur_cache_covered(const struct render_data* data, int index, const pixman_region32_t* pixels) {
  bool covered = false;
  pixman_region32_t sampled, part;
  pixman_region32_init(&sampled);
  pixman_region32_copy(&sampled, pixels);
  pixman_region32_init(&part);
  for (int i = index; i < data->entry_count && !covered; i++) {
    struct wlr_scene_node* node = data->entries[i].node;
    if (node->type != WLR_SCENE_NODE_BLUR) {
      continue;
    }
    struct wlr_scene_blur* blur = wlr_scene_blur_from_node(node);
    struct blur_data effective;
    if (blur->should_only_blur_bottom_layer || !scene_blur_node_effective(data->output->scene, blur, &effective)) {
      continue;
    }
    pixman_region32_copy(&part, &node->visible);
    pixman_region32_translate(&part, -data->output->x, -data->output->y);
    logical_to_buffer_coords(&part, data, true);
    pixman_region32_intersect(&part, &part, &sampled);
    if (pixman_region32_empty(&part)) {
      continue;
    }
    wlr_region_expand(&part, &part, blur_data_calc_size(&effective));
    covered = entries_opaque_above(data, i, &part);
    pixman_region32_union(&sampled, &sampled, &part);
  }
  pixman_region32_fini(&part);
  pixman_region32_fini(&sampled);
  return covered;
}

void scene_live_blur_cache_begin_draw(
    const struct render_data* data, struct fx_gles_render_pass* pass, struct wlr_scene_blur* blur,
    const pixman_region32_t* render_region, struct fx_render_blur_pass_options* options,
    struct live_blur_cache_draw* draw
) {
  *draw = (struct live_blur_cache_draw){.mode = FX_LIVE_BLUR_CACHE_NONE};
  pixman_region32_init(&draw->pixels);
  pixman_region32_init(&draw->texels);
  // An effect's capture holds only part of what lies beneath.
  if (options->backdrop != NULL
      || data->effect_capture
      || data->shadow_capture
      || pass->animation_depth != 0
      || data->backdrop_group != NULL) {
    return;
  }
  struct blur_data effective;
  if (!scene_blur_node_effective(data->output->scene, blur, &effective)) {
    return;
  }
  struct live_blur_cache_entry* entry = scene_live_blur_cache_entry(data, blur, &effective);
  if (entry == NULL) {
    return;
  }
  draw->entry = entry;
  draw->cache = data->output->live_blur_cache;
  if (entry->reuse) {
    // The planned damage keeps every redrawn pixel inside the kept pixels, also in the padding the frame restores:
    // a blur above samples it before that.
    pixman_region32_t outside;
    pixman_region32_init(&outside);
    pixman_region32_subtract(&outside, render_region, &entry->valid);
    const bool covered = pixman_region32_empty(&outside);
    pixman_region32_fini(&outside);
    if (covered) {
      draw->mode = FX_LIVE_BLUR_CACHE_USE;
      draw->cache->reuses++;
      entry->store_unused = false;
      entry->wasted_stores = 0;
      entry->store_pause = 0;
    } else {
      wlr_log(WLR_DEBUG, "Live blur redraws pixels it did not keep; blurring again");
      entry->reuse = false;
      entry_drop(entry);
    }
  }
  if (draw->mode == FX_LIVE_BLUR_CACHE_NONE) {
    if (entry->store_unused) {
      entry->store_unused = false;
      if (entry->wasted_stores < LIVE_BLUR_CACHE_WASTED_STORES) {
        entry->wasted_stores++;
      }
    }
    if (entry->wasted_stores >= LIVE_BLUR_CACHE_WASTED_STORES) {
      if (entry->store_pause > 0) {
        entry->store_pause--;
        return;
      }
      entry->store_pause = LIVE_BLUR_CACHE_STORE_PAUSE;
    }
    // Padding pixels are blurred from a partial backdrop and restored afterwards: only the rest is final.
    pixman_region32_subtract(&draw->pixels, render_region, &pass->blur_padding_region);
    // The level holds what the blur computed around the redrawn pixels only while that reach covers the texels
    // the final upsample reads.
    const int sample_size = entry_sample_size(entry);
    if (pixman_region32_empty(&draw->pixels)
        || sample_size / 2 < live_blur_cache_texel_margin(entry->radius)
        || scene_live_blur_cache_covered(data, entry_index(data, blur), &draw->pixels)) {
      return;
    }
    const int width = pass->buffer->buffer->width;
    const int height = pass->buffer->buffer->height;
    texels_for_pixels(&draw->texels, &draw->pixels, entry->radius, width, height);
    // All nodes share one level buffer, and where two nodes' texels meet their levels differ whenever one's
    // backdrop holds the other. A node beneath keeps its texels: its backdrop changes less often, as nothing
    // above it is part of it. So does a node above that this frame reuses. This node keeps no pixel that reads
    // them, and takes the texels of the other nodes above.
    const struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
    pixman_region32_t blocked;
    pixman_region32_init(&blocked);
    for (size_t i = 0; fbos != NULL && i < draw->cache->count; i++) {
      const struct live_blur_cache_entry* other = &draw->cache->entries[i];
      if (other != entry
          && other->generation == fbos->live_blur_generation
          && (other->reuse || !node_drawn_above(&other->blur->node, &entry->blur->node))) {
        texels_for_pixels(&blocked, &other->valid, other->radius, width, height);
      }
    }
    pixman_region32_intersect(&blocked, &blocked, &draw->texels);
    if (pixman_region32_not_empty(&blocked)) {
      pixman_region32_subtract(&draw->texels, &draw->texels, &blocked);
      // A pixel reads texels up to the margin plus one away from half its position.
      wlr_region_scale(&blocked, &blocked, 2.0f);
      wlr_region_expand(&blocked, &blocked, 2 * live_blur_cache_texel_margin(entry->radius) + 2);
      pixman_region32_subtract(&draw->pixels, &draw->pixels, &blocked);
    }
    pixman_region32_fini(&blocked);
    if (pixman_region32_empty(&draw->pixels)) {
      return;
    }
    draw->mode = FX_LIVE_BLUR_CACHE_STORE;
  }
  options->live_cache = draw->mode;
  options->live_cache_store = &draw->texels;
  options->live_cache_stored = &draw->stored;
}

void scene_live_blur_cache_end_draw(struct fx_gles_render_pass* pass, struct live_blur_cache_draw* draw) {
  struct live_blur_cache_entry* entry = draw->entry;
  if (draw->mode == FX_LIVE_BLUR_CACHE_STORE) {
    const struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
    if (!draw->stored || fbos == NULL) {
      entry_drop(entry);
    } else {
      if (entry->generation != fbos->live_blur_generation) {
        entry_drop(entry);
        entry->generation = fbos->live_blur_generation;
      }
      pixman_region32_union(&entry->valid, &entry->valid, &draw->pixels);
      entry->store_unused = true;
      // Nodes above whose pixels read the texels just stored lose those pixels.
      pixman_region32_t taken;
      pixman_region32_init(&taken);
      for (size_t i = 0; i < draw->cache->count; i++) {
        struct live_blur_cache_entry* other = &draw->cache->entries[i];
        if (other != entry && !other->reuse && node_drawn_above(&other->blur->node, &entry->blur->node)) {
          wlr_region_scale(&taken, &draw->texels, 2.0f);
          wlr_region_expand(&taken, &taken, 2 * live_blur_cache_texel_margin(other->radius) + 2);
          pixman_region32_subtract(&other->valid, &other->valid, &taken);
        }
      }
      pixman_region32_fini(&taken);
    }
  }
  pixman_region32_fini(&draw->pixels);
  pixman_region32_fini(&draw->texels);
}
