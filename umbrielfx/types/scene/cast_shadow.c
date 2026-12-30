#include "types/scene/cast_shadow.h"

#include "render/fx_renderer/effect.h"
#include "render/fx_renderer/fx_renderer.h"
#include "types/scene/capture_box.h"
#include "types/scene/effects.h"
#include "types/scene/live_blur_cache.h"
#include "types/scene/presentation.h"
#include "types/scene/render_animation.h"
#include "types/scene/render_fx_nodes.h"
#include "types/wlr_scene.h"
#include "umbrielfx/render/pass.h"
#include "umbrielfx/types/scene/shadow.h"

#include <math.h>
#include <wlr/util/region.h>

bool shadow_omits_border_effect(const struct scene_animation* animation) {
  const struct fx_effect_shader* shader = animation->shaders[FX_SLOT_BORDER_EFFECT];
  return shader != NULL && shader->shape_preserving;
}

static bool shadow_capture_reusable(
    const struct render_data* data, int shadow_index, struct wlr_scene_node* source, struct wlr_scene_node* outer_stop,
    int high, int low
) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  if (high >= shadow_index || (outer_stop != NULL && !node_belongs_to(source, outer_stop))) {
    return false;
  }
  const struct scene_animation* outer = outer_animation(data->entries[high].node, outer_stop, pass->buffer->renderer);
  if (outer == NULL || outer->node != source) {
    return false;
  }
  // Any animated node or nested shadow between shadow and source would overwrite the reusable shadow caster state.
  for (int k = shadow_index - 1; k > high; k--) {
    if (outer_animation(data->entries[k].node, outer_stop, pass->buffer->renderer) != NULL
        || animation_shadow_get(data->entries[k].node) != NULL) {
      return false;
    }
  }
  for (int k = low; k <= high; k++) {
    const enum wlr_scene_node_type type = data->entries[k].node->type;
    if (type == WLR_SCENE_NODE_SHADOW || type == WLR_SCENE_NODE_BLUR || type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
      return false;
    }
  }
  struct scene_animation* effect;
  wl_list_for_each(effect, &data->effects->animations, link) {
    if (!node_belongs_to(effect->node, source)) {
      continue;
    }
    if (effect->in_place
        || effect->light != NULL
        || shadow_omits_border_effect(effect)
        || effect->output_clip_enabled
        || (effect->isolation_group != NULL && pass->has_blur)) {
      return false;
    }
    for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
      if (fx_effect_shader_uses_history(effect->shaders[slot])) {
        return false;
      }
    }
  }
  return true;
}

// Whether the shadow of `source` is cast from what the source draws, because an effect can change its shape.
// Ancestor (workspace/overview) shaders already enclose both window and
// shadow. Capture only the window's own effects, never those ancestors twice.
// Closing snapshots follow their captured alpha even when the effect only
// fades: the client may already have cleared its content before unmap.
static bool
shadow_is_cast(const struct scene_effects* effects, struct wlr_scene_node* source, const struct fx_renderer* renderer) {
  struct scene_animation* effect;
  wl_list_for_each(effect, &effects->animations, link) {
    if (!node_belongs_to(effect->node, source)) {
      continue;
    }
    for (unsigned i = 0; i < FX_ANIMATION_SLOTS; i++) {
      const struct fx_effect_shader* shader = effect->shaders[i];
      if (shader != NULL
          && shader->renderer == renderer
          && (i == FX_SLOT_WINDOWS_OUT || !shader->shape_preserving)
          // A backdrop stays within the window's own shape.
          && shader->kind != FX_EFFECT_BACKDROP) {
        return true;
      }
    }
  }
  return false;
}

// Where a cast shadow falls relative to its source, in buffer pixels.
static struct wlr_box cast_shadow_offset(const struct wlr_scene_shadow* node, const struct render_data* data) {
  struct wlr_box origin = {.width = 1, .height = 1};
  struct wlr_box offset = {
      .x = node->blur_sigma - node->clipped_region.area.x + node->clip_outset,
      .y = node->blur_sigma - node->clipped_region.area.y + node->clip_outset,
      .width = 1,
      .height = 1,
  };
  transform_output_box(&origin, data);
  transform_output_box(&offset, data);
  return (struct wlr_box){.x = offset.x - origin.x, .y = offset.y - origin.y};
}

bool render_animation_shadow(
    struct render_list_entry* entry, int shadow_index, struct wlr_scene_node* outer_stop,
    const struct render_data* data, struct shadow_cached_capture* cached
) {
  struct animation_shadow* shadow = animation_shadow_get(entry->node);
  if (shadow == NULL || shadow->source == NULL || data->shadow_capture) {
    return false;
  }
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  struct wlr_scene_node* source = shadow->source;
  struct wlr_scene_node* stop = source->parent != NULL ? &source->parent->node : NULL;
  if (data->effects == NULL || !shadow_is_cast(data->effects, source, pass->buffer->renderer)) {
    return false;
  }
  int high = -1, low = 0;
  for (int i = 0; i < data->entry_count; i++) {
    if (node_belongs_to(data->entries[i].node, source)) {
      if (high < 0) {
        low = i;
      }
      high = i;
    }
  }
  if (high < 0) {
    return true;
  }
  struct wlr_box source_box = {0};
  int sx, sy;
  if (wlr_scene_node_coords(source, &sx, &sy)) {
    pixman_region32_t bounds;
    pixman_region32_init(&bounds);
    scene_node_bounds(source, sx, sy, &bounds);
    if (!pixman_region32_empty(&bounds)) {
      source_box = region_to_buffer_box(&bounds, scene_node_drawn_expand(source), data);
    }
    pixman_region32_fini(&bounds);
  }
  struct wlr_scene_shadow* node = shadow->shadow;
  struct wlr_box shadow_box = {
      .x = entry->x - data->logical.x,
      .y = entry->y - data->logical.y,
      .width = node->width,
      .height = node->height,
  };
  transform_node_box(&shadow_box, data, entry->node);
  const struct wlr_box caster_box =
      animation_capture_box(data, scene_animation_get(source), box_union(source_box, shadow_box), true);
  if (wlr_box_empty(&caster_box)) {
    return true;
  }
  pixman_region32_t clip;
  pixman_region32_init(&clip);
  pixman_region32_copy(&clip, &entry->node->visible);
  pixman_region32_translate(&clip, -data->logical.x, -data->logical.y);
  logical_to_buffer_coords(&clip, data, true);
  const struct scene_presentation presentation = scene_presentation_transform(entry->node);
  if (presentation.active) {
    scene_presentation_clip(entry->node, data, &clip);
  }
  pixman_region32_intersect(&clip, &clip, &data->damage);
  // Nothing of the shadow is repainted, so its caster is not needed.
  if (pixman_region32_empty(&clip)) {
    pixman_region32_fini(&clip);
    return true;
  }
  if (!fx_render_pass_begin_animation_box(pass, &caster_box)) {
    pixman_region32_fini(&clip);
    return false;
  }
  const bool reusable =
      cached->texture == NULL && shadow_capture_reusable(data, shadow_index, source, outer_stop, high, low);
  struct render_data capture;
  init_capture_render_data(&capture, data, &caster_box);
  // The blur reads the whole caster, and the damage need not cover the
  // source: a kept border-effect result does not grow it.
  pixman_region32_fini(&capture.damage);
  pixman_region32_init_rect(&capture.damage, 0, 0, caster_box.width, caster_box.height);
  capture.shadow_capture = true;
  capture.suppress_sample = !reusable;
  render_animated_range(data->entries, high, low, stop, &capture);
  pixman_region32_fini(&capture.damage);
  const struct wlr_box offset = cast_shadow_offset(node, data);
  const struct fx_render_cast_shadow_options shadow_options = {
      .softness = node->blur_sigma * data->scale,
      .offset_x = offset.x,
      .offset_y = offset.y,
      .color = {shadow->color[0], shadow->color[1], shadow->color[2], shadow->color[3]},
      .outline = shadow_clip_shape(node, data, entry->x - data->logical.x, entry->y - data->logical.y),
      .outline_outset = node->clip_outset * data->scale,
      .clip = &clip,
  };
  struct wlr_texture* reused = NULL;
  const bool rendered = fx_render_pass_end_animation_shadow(pass, &shadow_options, reusable ? &reused : NULL);
  if (rendered && reused != NULL) {
    cached->node = source;
    cached->box = caster_box;
    cached->texture = reused;
  }
  pixman_region32_fini(&clip);
  return rendered;
}

void draw_cached_caster(
    struct shadow_cached_capture* cached, struct scene_animation* animation, const struct render_data* data
) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  int lx, ly;
  wlr_scene_node_coords(animation->node, &lx, &ly);
  pixman_region32_t bounds;
  pixman_region32_init(&bounds);
  scene_node_exact_bounds(animation->node, lx, ly, &bounds);
  pixman_region32_t clip;
  if (scene_animation_clip(animation->node, lx, ly, data, &clip)) {
    pixman_region32_intersect(&clip, &clip, &data->damage);
  } else {
    pixman_region32_copy(&clip, &data->damage);
  }
  struct wlr_box dst_box = {0};
  if (!pixman_region32_empty(&bounds)) {
    const struct wlr_box drawn_box = region_to_buffer_box(&bounds, animation_expand(animation), data);
    wlr_box_intersection(&dst_box, &drawn_box, &cached->box);
  }
  if (!wlr_box_empty(&dst_box)) {
    const struct fx_render_texture_options options = {
        .base = {
            .texture = cached->texture,
            .src_box =
                {
                    .x = (double)(dst_box.x - cached->box.x),
                    .y = (double)(dst_box.y - cached->box.y),
                    .width = (double)dst_box.width,
                    .height = (double)dst_box.height,
                },
            .dst_box = dst_box,
            .clip = &clip,
            .filter_mode = WLR_SCALE_FILTER_NEAREST,
            .blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
            .transfer_function = pass->has_color_transform ? WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR : 0,
        },
    };
    fx_render_pass_add_texture(pass, &options);
  }
  pixman_region32_fini(&bounds);
  pixman_region32_fini(&clip);
  fx_render_pass_release_shadow_caster(pass, cached->texture);
  *cached = (struct shadow_cached_capture){0};
}

bool damage_cast_shadows(
    struct wlr_scene_output* scene_output, const struct scene_effects* effects, const struct render_data* data,
    pixman_region32_t* damage
) {
  const struct fx_renderer* renderer = fx_get_renderer(scene_output->output->renderer);
  pixman_region32_t cast;
  pixman_region32_init(&cast);
  for (int i = 0; i < data->entry_count; i++) {
    struct wlr_scene_node* node = data->entries[i].node;
    const struct animation_shadow* shadow = node->type == WLR_SCENE_NODE_SHADOW ? animation_shadow_get(node) : NULL;
    int x, y;
    if (shadow == NULL
        || shadow->source == NULL
        || shadow->source_serial <= scene_output->cast_shadow_clock
        || !wlr_scene_node_coords(shadow->source, &x, &y)
        || !shadow_is_cast(effects, shadow->source, renderer)) {
      continue;
    }
    pixman_region32_t region;
    pixman_region32_init(&region);
    scene_node_bounds(shadow->source, x, y, &region);
    // The box the shadow was laid out for: content that was just hidden is no longer in the bounds.
    const struct wlr_scene_shadow* cast_node = shadow->shadow;
    const struct wlr_box hole = cast_node->clipped_region.area;
    pixman_region32_union_rect(
        &region, &region, data->entries[i].x + hole.x - cast_node->clip_outset,
        data->entries[i].y + hole.y - cast_node->clip_outset, cast_node->width - 2 * (int)cast_node->blur_sigma,
        cast_node->height - 2 * (int)cast_node->blur_sigma
    );
    const struct wlr_box source = region_to_buffer_box(&region, scene_node_drawn_expand(shadow->source), data);
    pixman_region32_intersect_rect(&region, damage, source.x, source.y, source.width, source.height);
    if (pixman_region32_not_empty(&region)) {
      const struct wlr_box offset = cast_shadow_offset(cast_node, data);
      const float softness = cast_node->blur_sigma * data->scale;
      pixman_region32_translate(&region, offset.x, offset.y);
      // The blur's own reach, and the texel its reduced intermediate interpolates across.
      wlr_region_expand(&region, &region, (int)ceilf(softness + fmaxf(1.0F, softness / 8.0F)) + 1);
      pixman_region32_t visible;
      pixman_region32_init(&visible);
      pixman_region32_copy(&visible, &node->visible);
      pixman_region32_translate(&visible, -data->logical.x, -data->logical.y);
      logical_to_buffer_coords(&visible, data, true);
      pixman_region32_intersect(&region, &region, &visible);
      pixman_region32_fini(&visible);
      pixman_region32_union(&cast, &cast, &region);
    }
    pixman_region32_fini(&region);
  }
  scene_output->cast_shadow_clock = scene_output->scene->cast_shadow_clock;
  pixman_region32_intersect_rect(&cast, &cast, 0, 0, scene_output->output->width, scene_output->output->height);
  // Before subtracting the source's own damage: a blur drawn between shadow and source ignored that damage.
  scene_live_blur_cache_damage(scene_output, &cast);
  pixman_region32_subtract(&cast, &cast, damage);
  const bool grew = pixman_region32_not_empty(&cast);
  if (grew) {
    pixman_region32_union(damage, damage, &cast);
    wlr_damage_ring_add(&scene_output->damage_ring, &cast);
  }
  pixman_region32_fini(&cast);
  return grew;
}
