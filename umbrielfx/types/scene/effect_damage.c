#include "types/scene/effect_damage.h"

#include "render/fx_renderer/effect.h"
#include "types/scene/border_effect.h"
#include "types/scene/capture_box.h"
#include "types/scene/cast_shadow.h"
#include "types/scene/effects.h"
#include "types/scene/live_blur_cache.h"
#include "types/scene/output_effects.h"
#include "types/wlr_scene.h"

#include <wlr/types/wlr_output.h>
#include <wlr/util/region.h>

void scene_output_damage_box_quiet(struct wlr_scene_output* scene_output, const struct wlr_box* box) {
  pixman_region32_t damage;
  pixman_region32_init_rect(&damage, box->x, box->y, box->width, box->height);
  pixman_region32_intersect_rect(&damage, &damage, 0, 0, scene_output->output->width, scene_output->output->height);
  scene_live_blur_cache_damage(scene_output, &damage);
  wlr_damage_ring_add(&scene_output->damage_ring, &damage);
  pixman_region32_union(&scene_output->pending_commit_damage, &scene_output->pending_commit_damage, &damage);
  pixman_region32_fini(&damage);
}

bool region_touches_box(const pixman_region32_t* region, const struct wlr_box* box) {
  const pixman_box32_t rect = {.x1 = box->x, .y1 = box->y, .x2 = box->x + box->width, .y2 = box->y + box->height};
  return pixman_region32_contains_rectangle(region, &rect) != PIXMAN_REGION_OUT;
}

// Transforms an output-local logical box to buffer coordinates, clipped to the
// buffer so commit and render damage stay inside it. False when nothing is left.
static bool effect_buffer_box(struct wlr_box* box, const struct render_data* data) {
  if (box->width <= 0 || box->height <= 0) {
    return false;
  }
  transform_output_box(box, data);
  struct wlr_box buffer_box = {.width = data->trans_width, .height = data->trans_height};
  if (data->transform & WL_OUTPUT_TRANSFORM_90) {
    buffer_box.width = data->trans_height;
    buffer_box.height = data->trans_width;
  }
  return wlr_box_intersection(box, box, &buffer_box);
}

bool animation_effect_box(struct scene_animation* animation, const struct render_data* data, struct wlr_box* box) {
  int lx, ly;
  if (!wlr_scene_node_coords(animation->node, &lx, &ly)) {
    return false;
  }
  pixman_region32_t bounds;
  pixman_region32_init(&bounds);
  scene_node_exact_bounds(animation->node, lx, ly, &bounds);
  if (pixman_region32_empty(&bounds)) {
    pixman_region32_fini(&bounds);
    return false;
  }
  const int expand = animation_expand(animation);
  const pixman_box32_t* node_extents = pixman_region32_extents(&bounds);
  struct wlr_box logical_box = {
      .x = node_extents->x1 - data->logical.x,
      .y = node_extents->y1 - data->logical.y,
      .width = node_extents->x2 - node_extents->x1,
      .height = node_extents->y2 - node_extents->y1,
  };
  wlr_region_expand(&bounds, &bounds, expand);
  int rx, ry;
  // The light is drawn from this box's result, so damage over either covers both.
  if (animation->light != NULL && wlr_scene_node_coords(&animation->light->rect->node, &rx, &ry)) {
    const struct wlr_scene_rect* rect = animation->light->rect;
    pixman_region32_union_rect(&bounds, &bounds, rx, ry, rect->width, rect->height);
  }
  const pixman_box32_t* extents = pixman_region32_extents(&bounds);
  *box = (struct wlr_box){
      .x = extents->x1 - data->logical.x,
      .y = extents->y1 - data->logical.y,
      .width = extents->x2 - extents->x1,
      .height = extents->y2 - extents->y1,
  };
  pixman_region32_fini(&bounds);
  // Composites grow the node's buffer box by the rounded-up expand, which at a
  // fractional scale can reach a pixel past the scaled logical margin.
  struct wlr_box node_box = logical_box;
  transform_output_box(&node_box, data);
  const struct wlr_box drawn = fx_effect_composite_drawn_box(&node_box, &logical_box, expand);
  if (!effect_buffer_box(box, data)) {
    *box = (struct wlr_box){0};
  }
  struct wlr_box buffer_box = {.width = data->trans_width, .height = data->trans_height};
  if (data->transform & WL_OUTPUT_TRANSFORM_90) {
    buffer_box.width = data->trans_height;
    buffer_box.height = data->trans_width;
  }
  struct wlr_box drawn_box;
  if (wlr_box_intersection(&drawn_box, &drawn, &buffer_box)) {
    *box = wlr_box_empty(box) ? drawn_box : box_union(*box, drawn_box);
  }
  return !wlr_box_empty(box);
}

// Whether `damage` touches `box` without covering it.
static bool damage_reaches_box(pixman_region32_t* damage, const struct wlr_box* box) {
  pixman_box32_t rect = {.x1 = box->x, .y1 = box->y, .x2 = box->x + box->width, .y2 = box->y + box->height};
  return pixman_region32_contains_rectangle(damage, &rect) == PIXMAN_REGION_PART;
}

// Adds `box` to `damage` when the region touches it without covering it.
// Returns true only on real growth.
static bool damage_grow_to_box(
    struct wlr_scene_output* scene_output, pixman_region32_t* damage, const struct wlr_box* box, bool commit
) {
  if (!damage_reaches_box(damage, box)) {
    return false; // untouched, or already covered
  }
  pixman_region32_union_rect(damage, damage, box->x, box->y, box->width, box->height);
  if (commit) {
    scene_output_damage_box_quiet(scene_output, box);
  }
  return true;
}

bool expand_damage_to_effects(
    struct wlr_scene_output* scene_output, struct scene_effects* effects,
    const struct scene_output_effects* output_effects, const struct render_data* data, pixman_region32_t* damage,
    bool commit
) {
  const bool box_effects = effects != NULL && (effects->persistent > 0 || effects->bounded > 0);
  if (!box_effects && !output_effects_active(output_effects)) {
    return false;
  }
  struct wlr_box screen_box = {0}, cursor_box = {0};
  if (output_effects != NULL && (output_effects->screen != NULL || output_effects->zoom_factor > 1.0)) {
    screen_box = (struct wlr_box){.width = data->logical.width, .height = data->logical.height};
    effect_buffer_box(&screen_box, data);
  }
  if (output_effects != NULL && output_effects->cursor != NULL && output_effects->pointer_visible) {
    cursor_box = output_effects_cursor_box(output_effects, data->logical.width, data->logical.height);
    effect_buffer_box(&cursor_box, data);
  }
  bool grew_any = false;
  bool grew;
  // Once per commit: a shadow's own damage doesn't change its source, and the ring carries it to later buffers.
  bool shadows = commit && box_effects;
  do {
    grew = false;
    if (box_effects) {
      struct scene_animation* animation;
      wl_list_for_each(animation, &effects->animations, link) {
        struct wlr_box box;
        if (animation->full_damage_box && animation_effect_box(animation, data, &box)) {
          const int support = fx_effect_shader_backdrop_support(animation->shaders[FX_SLOT_WINDOW], data->scale);
          box.x -= support;
          box.y -= support;
          box.width += 2 * support;
          box.height += 2 * support;
          const bool rotated = data->transform & WL_OUTPUT_TRANSFORM_90;
          const struct wlr_box buffer_box = {
              .width = rotated ? data->trans_height : data->trans_width,
              .height = rotated ? data->trans_width : data->trans_height,
          };
          // Test damage against the sampling support too. A kept border result
          // reads no input, so it still repaints only the damage it receives.
          if (wlr_box_intersection(&box, &box, &buffer_box)
              && damage_reaches_box(damage, &box)
              && !border_effect_kept(animation, data)) {
            grew |= damage_grow_to_box(scene_output, damage, &box, commit);
          }
        }
      }
    }
    if (!wlr_box_empty(&screen_box)) {
      grew |= damage_grow_to_box(scene_output, damage, &screen_box, commit);
    }
    if (!wlr_box_empty(&cursor_box)) {
      grew |= damage_grow_to_box(scene_output, damage, &cursor_box, commit);
    }
    if (!grew && shadows) {
      shadows = false;
      grew = damage_cast_shadows(scene_output, effects, data, damage);
    }
    grew_any |= grew;
  } while (grew);
  return grew_any;
}
