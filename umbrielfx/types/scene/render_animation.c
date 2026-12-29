#include "types/scene/render_animation.h"

#include "render/fx_renderer/fx_renderer.h"
#include "types/scene/clip.h"
#include "types/scene/effects.h"
#include "types/scene/output_effects.h"
#include "types/scene/presentation.h"
#include "types/scene/render_fx_nodes.h"
#include "types/wlr_scene.h"
#include "umbrielfx/render/pass.h"
#include "umbrielfx/types/wlr_scene.h"

#include <math.h>
#include <pixman.h>
#include <sys/param.h>
#include <wlr/util/region.h>
#include <wlr/util/transform.h>

static struct scene_animation*
outer_animation(struct wlr_scene_node* node, struct wlr_scene_node* stop, struct fx_renderer* renderer) {
  struct scene_animation* outer = NULL;
  for (; node != NULL && node != stop; node = node->parent != NULL ? &node->parent->node : NULL) {
    struct scene_animation* animation = scene_animation_get(node);
    if (animation == NULL) {
      continue;
    }
    for (unsigned i = 0; i < FX_ANIMATION_SLOTS; i++) {
      if (animation->shaders[i] != NULL && animation->shaders[i]->renderer == renderer) {
        outer = animation;
        break;
      }
    }
  }
  return outer;
}

static struct wlr_box
region_to_buffer_box(const pixman_region32_t* bounds, int expand, const struct render_data* data) {
  pixman_region32_t work;
  pixman_region32_init(&work);
  pixman_region32_copy(&work, bounds);
  if (expand > 0) {
    wlr_region_expand(&work, &work, expand);
  }
  pixman_region32_translate(&work, -data->logical.x, -data->logical.y);
  logical_to_buffer_coords(&work, data, true);
  const pixman_box32_t* extents = pixman_region32_extents(&work);
  const struct wlr_box box = {
      .x = extents->x1,
      .y = extents->y1,
      .width = extents->x2 - extents->x1,
      .height = extents->y2 - extents->y1,
  };
  pixman_region32_fini(&work);
  return box;
}

static int round_capture_extent(int extent) { return (extent + 127) / 128 * 128; }

// Size the capture before clipping it to the target so crossing an output edge doesn't resize the buffer.
static struct wlr_box animation_capture_box(
    const struct render_data* data, struct scene_animation* animation, struct wlr_box box, bool shadow
) {
  const struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  const int target_w = pass->buffer->buffer->width, target_h = pass->buffer->buffer->height;
  const struct wlr_box target = {.width = target_w, .height = target_h};
  struct wlr_box clipped;
  if (!wlr_box_intersection(&clipped, &box, &target)) {
    return (struct wlr_box){0};
  }
  const struct fx_effect_shader* close = animation != NULL ? animation->shaders[FX_SLOT_WINDOWS_OUT] : NULL;
  if (close != NULL && close->shape_preserving && close->renderer == pass->buffer->renderer) {
    // Keep the largest extent on each axis so shrinking doesn't require new scratch buffers.
    // The transition spans outputs, so compare sizes before output rotation and scaling.
    struct close_capture_size* size = shadow ? &animation->close_shadow : &animation->close_content;
    const bool rotated = data->transform & WL_OUTPUT_TRANSFORM_90;
    const double scale = data->scale;
    size->width = fmax(size->width, (rotated ? box.height : box.width) / scale);
    size->height = fmax(size->height, (rotated ? box.width : box.height) / scale);
    const int width = (int)lround((rotated ? size->height : size->width) * scale);
    const int height = (int)lround((rotated ? size->width : size->height) * scale);
    box.x -= (width - box.width) / 2;
    box.y -= (height - box.height) / 2;
    box.width = width;
    box.height = height;
  }
  const int w = MIN(round_capture_extent(box.width), target_w);
  const int h = MIN(round_capture_extent(box.height), target_h);
  const int x = MIN(MAX(box.x, 0), target_w - w);
  const int y = MIN(MAX(box.y, 0), target_h - h);
  return (struct wlr_box){.x = x, .y = y, .width = w, .height = h};
}

struct wlr_box box_union(struct wlr_box a, struct wlr_box b) {
  if (wlr_box_empty(&a)) {
    return b;
  }
  if (wlr_box_empty(&b)) {
    return a;
  }
  const int x1 = a.x < b.x ? a.x : b.x;
  const int y1 = a.y < b.y ? a.y : b.y;
  const int x2 = a.x + a.width > b.x + b.width ? a.x + a.width : b.x + b.width;
  const int y2 = a.y + a.height > b.y + b.height ? a.y + a.height : b.y + b.height;
  return (struct wlr_box){.x = x1, .y = y1, .width = x2 - x1, .height = y2 - y1};
}

struct shadow_cached_capture {
  struct wlr_scene_node* node;
  struct wlr_box box;
  struct wlr_texture* texture;
};

// A shape-preserving border effect leaves the window its regular shadow, so a
// shadow that is cast for another reason leaves out what the effect draws.
static bool shadow_omits_border_effect(const struct scene_animation* animation) {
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

// The flat render list retains subtree order. Capture contiguous descendants
// once, recursively resolving their own effects before compositing the group.
static bool scene_animation_clip(
    struct wlr_scene_node* node, int lx, int ly, const struct render_data* data, pixman_region32_t* clip
) {
  pixman_region32_init(clip);
  bool has_clip = scene_node_ancestor_clip(node, lx, ly, clip);
  pixman_region32_t own_clip;
  pixman_region32_init(&own_clip);
  if (scene_node_local_clip(node, lx, ly, &own_clip)) {
    if (has_clip) {
      pixman_region32_intersect(clip, clip, &own_clip);
    } else {
      pixman_region32_copy(clip, &own_clip);
    }
    has_clip = true;
  }
  pixman_region32_fini(&own_clip);
  if (has_clip) {
    pixman_region32_translate(clip, -data->logical.x, -data->logical.y);
    logical_to_buffer_coords(clip, data, false);
    if (scene_presentation_transform(node).active) {
      scene_presentation_clip(node, data, clip);
    }
  }
  return has_clip;
}

static bool drag_offscreen_capture_box(
    struct scene_animation* animation, const struct render_data* data, const pixman_region32_t* bounds,
    struct wlr_box* capture_box
) {
  if (data->full_capture || animation->shaders[FX_SLOT_DRAG] == NULL) {
    return false;
  }
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  const int own_non_drag = animation_expand_excluding(animation, FX_SLOT_DRAG);
  const int subtree_expand = scene_subtree_effect_expand(animation->node);
  const int undeformed_expand = own_non_drag > subtree_expand ? own_non_drag : subtree_expand;
  const struct wlr_box raw_box = region_to_buffer_box(bounds, undeformed_expand, data);
  const struct wlr_box target = {.width = pass->buffer->buffer->width, .height = pass->buffer->buffer->height};
  if (wlr_box_empty(&raw_box) || wlr_box_contains_box(&target, &raw_box)) {
    return false;
  }
  *capture_box = region_to_buffer_box(bounds, scene_node_drawn_expand(animation->node), data);
  capture_box->width = round_capture_extent(capture_box->width);
  capture_box->height = round_capture_extent(capture_box->height);
  return true;
}

bool blur_node_in_suboutput_capture(
    struct wlr_scene_node* node, const struct render_data* data, const struct fx_gles_render_pass* pass
) {
  if (data->effects == NULL) {
    return false;
  }
  for (struct wlr_scene_node* cur = node->parent != NULL ? &node->parent->node : NULL; cur != NULL;
       cur = cur->parent != NULL ? &cur->parent->node : NULL) {
    const struct scene_animation* anc = scene_animation_get(cur);
    if (anc == NULL) {
      continue;
    }
    if (anc->isolation_group != NULL) {
      return true;
    }
    for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
      const struct fx_effect_shader* shader = anc->shaders[slot];
      if (shader != NULL && shader->renderer == pass->buffer->renderer && !fx_slot_in_place(slot)) {
        return true;
      }
    }
  }
  return false;
}

static void
init_capture_render_data(struct render_data* capture, const struct render_data* data, const struct wlr_box* box) {
  *capture = *data;
  capture->capture_x -= box->x;
  capture->capture_y -= box->y;
  pixman_region32_init(&capture->damage);
  pixman_region32_copy(&capture->damage, &data->damage);
  pixman_region32_translate(&capture->damage, -box->x, -box->y);
  pixman_region32_intersect_rect(&capture->damage, &capture->damage, 0, 0, box->width, box->height);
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

static bool render_animation_shadow(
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
  const struct clipped_fregion outline =
      shadow_clip_shape(node, data, entry->x - data->logical.x, entry->y - data->logical.y, data->transform);
  struct wlr_texture* reused = NULL;
  bool rendered = fx_render_pass_end_animation_shadow(
      pass, node->blur_sigma * data->scale, offset.x, offset.y, shadow->color, &outline,
      node->clip_outset * data->scale, &clip, reusable ? &reused : NULL
  );
  if (rendered && reused != NULL) {
    cached->node = source;
    cached->box = caster_box;
    cached->texture = reused;
  }
  pixman_region32_fini(&clip);
  return rendered;
}

// The border node a border slot composites: the node itself, or the single
// enabled border child of a tree (a view's border tree). `hole` comes back in
// buffer coordinates relative to the composite's origin, in unrotated texture axes.
static bool scene_border_geometry(
    struct wlr_scene_node* node, int lx, int ly, const struct render_data* data, const struct wlr_box* box,
    struct fx_effect_geometry* geometry
) {
  struct wlr_scene_border* border = NULL;
  int bx = lx, by = ly;
  if (node->type == WLR_SCENE_NODE_BORDER) {
    border = wlr_scene_border_from_node(node);
  } else if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_node* child;
    wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
      if (child->enabled && child->type == WLR_SCENE_NODE_BORDER) {
        if (border != NULL) {
          return false;
        }
        border = wlr_scene_border_from_node(child);
        bx = lx + child->x;
        by = ly + child->y;
      }
    }
  }
  if (border == NULL) {
    return false;
  }
  struct wlr_box hole = border->clipped_region.area;
  hole.x += bx - data->logical.x;
  hole.y += by - data->logical.y;
  transform_node_box(&hole, data, &border->node);
  hole.x -= box->x;
  hole.y -= box->y;
  // Shader UVs undo the output transform, including reflections.
  wlr_box_transform(&hole, &hole, data->transform, box->width, box->height);
  geometry->hole = hole;
  geometry->radius[0] = border->clipped_region.corners.top_left * data->scale;
  geometry->radius[1] = border->clipped_region.corners.top_right * data->scale;
  geometry->radius[2] = border->clipped_region.corners.bottom_right * data->scale;
  geometry->radius[3] = border->clipped_region.corners.bottom_left * data->scale;
  return true;
}

// Whether a border slot's composite on this pass emits light.
static bool border_effect_emits_light(const struct scene_animation* animation, const struct render_data* data) {
  return animation->light != NULL
      && animation->light->rect->node.enabled
      && !data->shadow_capture
      && (!data->effect_capture || data->capture_exclusion)
      && data->backdrop_group == NULL;
}

static struct fx_effect_light_cache*
border_effect_light_cache(const struct scene_animation* animation, const struct render_data* data) {
  return data->effect_capture ? animation->light->capture_cache : animation->light->cache;
}

// Sets `light` to the cache a border-effect composite on this pass emits
// into, or NULL when it emits none. False when it would emit without a cache,
// so no result can be kept.
static bool border_effect_light(
    const struct scene_animation* animation, const struct render_data* data, struct fx_effect_light_cache** light
) {
  *light = border_effect_emits_light(animation, data) ? border_effect_light_cache(animation, data) : NULL;
  return *light != NULL || !border_effect_emits_light(animation, data);
}

// A border or rect, or a tree of them without effects of their own: what it
// draws changes only through updates of these nodes.
static bool kept_effect_subtree(struct wlr_scene_node* node) {
  if (node->type == WLR_SCENE_NODE_BORDER || node->type == WLR_SCENE_NODE_RECT) {
    return true;
  }
  if (node->type != WLR_SCENE_NODE_TREE) {
    return false;
  }
  struct wlr_scene_node* child;
  wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
    if (child->enabled
        && ((child->type != WLR_SCENE_NODE_BORDER && child->type != WLR_SCENE_NODE_RECT)
            || scene_animation_get(child) != NULL)) {
      return false;
    }
  }
  return true;
}

// Fills `key` when the node's border-effect result may be kept between
// frames: the border effect is its only slot, the program is cacheable, the
// subtree changes only through node updates, and the composite draws into this
// output with the slot's own history, or into a shadow caster's capture. The
// key's boxes are in output buffer coordinates; `box` receives the composite
// box in this pass's coordinates.
// Pinned by effects-kept-border-effect.
static bool border_effect_cache_key(
    struct scene_animation* animation, const struct render_data* data, struct fx_effect_cache_key* key,
    struct wlr_box* box
) {
  struct fx_effect_shader* shader = animation->shaders[FX_SLOT_BORDER_EFFECT];
  if (!animation->persistent
      || shader == NULL
      || &shader->renderer->wlr_renderer != data->output->output->renderer
      || !fx_effect_shader_cacheable(shader)
      || animation->isolation_group != NULL
      || data->backdrop_group != NULL
      || data->workspace_group != NULL
      || data->full_capture
      || (!data->shadow_capture && (data->capture_x != 0 || data->capture_y != 0))
      || workspace_repeated(animation->node, data)) {
    return false;
  }
  for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
    if (slot != FX_SLOT_BORDER_EFFECT && animation->shaders[slot] != NULL) {
      return false;
    }
  }
  int lx, ly;
  if (!kept_effect_subtree(animation->node) || !wlr_scene_node_coords(animation->node, &lx, &ly)) {
    return false;
  }
  pixman_region32_t bounds;
  pixman_region32_init(&bounds);
  scene_node_bounds(animation->node, lx, ly, &bounds);
  if (pixman_region32_empty(&bounds)) {
    pixman_region32_fini(&bounds);
    return false;
  }
  const pixman_box32_t* extents = pixman_region32_extents(&bounds);
  *key = (struct fx_effect_cache_key){
      .serial = animation->content_serial,
      .shader = shader,
      .logical_box =
          {
              .x = extents->x1 - data->logical.x,
              .y = extents->y1 - data->logical.y,
              .width = extents->x2 - extents->x1,
              .height = extents->y2 - extents->y1,
          },
      .scale = data->scale,
      .transform = data->transform,
      .expand = animation_expand(animation),
  };
  pixman_region32_fini(&bounds);
  // A shadow caster's capture is the output's buffer translated.
  struct render_data output_data = *data;
  output_data.capture_x = 0;
  output_data.capture_y = 0;
  key->box = key->logical_box;
  transform_output_box(&key->box, &output_data);
  key->has_geometry = fx_effect_shader_kind(shader) == FX_EFFECT_BORDER
      && scene_border_geometry(animation->node, lx, ly, &output_data, &key->box, &key->geometry);
  *box = key->box;
  box->x += data->capture_x;
  box->y += data->capture_y;
  return true;
}

// The capture depth at which a border-effect composite may draw a kept
// result: straight into the output, or into a shadow caster opened there.
static unsigned kept_border_effect_depth(const struct render_data* data) { return data->shadow_capture ? 1 : 0; }

// Whether the history entry of this output and role holds a result committed
// for `key`, in this pass's format and color handling when there is a pass.
static bool border_effect_result_matches(
    struct scene_animation* animation, const struct render_data* data, const struct fx_effect_cache_key* key
) {
  struct fx_effect_light_cache* light;
  if (!border_effect_light(animation, data, &light)) {
    return false;
  }
  const struct fx_gles_render_pass* pass = data->render_pass != NULL ? fx_get_render_pass(data->render_pass) : NULL;
  return fx_effect_cache_matches(
      &animation->histories[FX_SLOT_BORDER_EFFECT], data->output->output,
      animation->shaders[FX_SLOT_BORDER_EFFECT]->renderer, data->effect_capture ? 1 : 0, key, light, pass
  );
}

// Whether this frame draws the node's border effect straight into the output
// from its kept result: the slot is cacheable here, and the last result
// committed on this output and role was drawn from the inputs the key holds
// now. Damage expansion asks this with the same answer drawing gets, so a
// result kept for one is kept for the other; with a pass it also compares the
// result's format.
static bool border_effect_kept(struct scene_animation* animation, const struct render_data* data) {
  struct fx_effect_cache_key key;
  struct wlr_box box;
  const struct fx_gles_render_pass* pass = data->render_pass != NULL ? fx_get_render_pass(data->render_pass) : NULL;
  return (pass == NULL || pass->animation_depth == kept_border_effect_depth(data))
      && border_effect_cache_key(animation, data, &key, &box)
      && border_effect_result_matches(animation, data, &key);
}

// Removes from `region`, in buffer coordinates, the whole pixels that the
// animation's border effect always leaves transparent.
static void region_subtract_effect_interior(
    pixman_region32_t* region, const struct scene_animation* animation, const struct render_data* data
) {
  const struct wlr_box interior = animation_effect_interior(animation);
  if (wlr_box_empty(&interior)) {
    return;
  }
  const int x1 = (int)ceilf((interior.x - data->logical.x) * data->scale);
  const int y1 = (int)ceilf((interior.y - data->logical.y) * data->scale);
  const int x2 = (int)floorf((interior.x + interior.width - data->logical.x) * data->scale);
  const int y2 = (int)floorf((interior.y + interior.height - data->logical.y) * data->scale);
  struct wlr_box box = {.x = x1, .y = y1, .width = x2 - x1, .height = y2 - y1};
  if (wlr_box_empty(&box)) {
    return;
  }
  wlr_box_transform(&box, &box, wlr_output_transform_invert(data->transform), data->trans_width, data->trans_height);
  pixman_region32_t skipped;
  pixman_region32_init_rect(
      &skipped, box.x + data->capture_x, box.y + data->capture_y, (unsigned)box.width, (unsigned)box.height
  );
  pixman_region32_subtract(region, region, &skipped);
  pixman_region32_fini(&skipped);
}

// Draws the kept result over `box` where this frame's damage reaches it,
// clipped like the composite it replaces. False when drawing failed.
static bool draw_kept_border_effect(
    struct scene_animation* animation, const struct render_data* data, const struct fx_effect_cache_key* key,
    const struct wlr_box* box, const pixman_region32_t* ancestor_clip, const struct wlr_box* output_box
) {
  struct fx_effect_light_cache* light;
  if (!border_effect_light(animation, data, &light)) {
    return false;
  }
  pixman_region32_t clip;
  pixman_region32_init(&clip);
  pixman_region32_copy(&clip, &data->damage);
  if (ancestor_clip != NULL) {
    pixman_region32_intersect(&clip, &clip, ancestor_clip);
  }
  if (output_box != NULL) {
    pixman_region32_intersect_rect(&clip, &clip, output_box->x, output_box->y, output_box->width, output_box->height);
  }
  region_subtract_effect_interior(&clip, animation, data);
  const struct fx_effect_composite composite = {
      .shader = animation->shaders[FX_SLOT_BORDER_EFFECT],
      .parameters = &animation->parameters[FX_SLOT_BORDER_EFFECT],
      .box = *box,
      .logical_box = key->logical_box,
      .transform = data->transform,
      .expand = key->expand,
      .output_clip = &clip,
      .history = &animation->histories[FX_SLOT_BORDER_EFFECT],
      .output = data->output->output,
      .light = light,
      .role = data->effect_capture ? 1 : 0,
      .cache = key,
  };
  const bool drawn = fx_render_pass_draw_effect_cache(fx_get_render_pass(data->render_pass), &composite);
  pixman_region32_fini(&clip);
  return drawn;
}

// Whether `clip` covers every pixel of the composite over `box` that a later
// frame may draw from a kept result: the drawn box within the target, the
// ancestor clip, and the animation's output clip, without the client hole.
static bool kept_result_complete(
    const struct scene_animation* animation, const struct render_data* data, const struct fx_effect_cache_key* key,
    const struct wlr_box* box, const pixman_region32_t* clip, const pixman_region32_t* ancestor_clip,
    const struct wlr_box* output_box
) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  struct wlr_box drawn = fx_effect_composite_drawn_box(box, &key->logical_box, key->expand);
  pixman_region32_t missing;
  pixman_region32_init_rect(&missing, drawn.x, drawn.y, drawn.width, drawn.height);
  pixman_region32_intersect_rect(&missing, &missing, 0, 0, pass->buffer->buffer->width, pass->buffer->buffer->height);
  if (ancestor_clip != NULL) {
    pixman_region32_intersect(&missing, &missing, ancestor_clip);
  }
  if (output_box != NULL) {
    pixman_region32_intersect_rect(
        &missing, &missing, output_box->x, output_box->y, output_box->width, output_box->height
    );
  }
  region_subtract_effect_interior(&missing, animation, data);
  pixman_region32_subtract(&missing, &missing, clip);
  const bool complete = pixman_region32_empty(&missing);
  pixman_region32_fini(&missing);
  return complete;
}

// The in-place mask's corner radii: a rect's or buffer's own, or a tree's
// first enabled buffer (the toplevel surface). When that buffer has a corner
// box (its content inside client-side margins), `box` receives it in layout
// coordinates; otherwise it receives the node's own rectangle. Return its owner
// so the mask includes corrections below the animated tree.
static struct wlr_scene_node*
in_place_shape(struct wlr_scene_node* node, int lx, int ly, float corners[4], struct wlr_box* box) {
  *box = (struct wlr_box){0};
  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_node* child;
    struct wlr_scene_node* surface = NULL;
    wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
      if (child->enabled && child->type == WLR_SCENE_NODE_BUFFER) {
        surface = child;
        break;
      }
    }
    if (surface == NULL) {
      return NULL;
    }
    node = surface;
    lx += surface->x;
    ly += surface->y;
  }
  const struct fx_corner_radii* radii = NULL;
  if (node->type == WLR_SCENE_NODE_RECT) {
    radii = &wlr_scene_rect_from_node(node)->corners;
  } else if (node->type == WLR_SCENE_NODE_BUFFER) {
    const struct wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(node);
    radii = &buffer->corners;
    if (!wlr_box_empty(&buffer->corner_box)) {
      *box = buffer->corner_box;
      box->x += lx;
      box->y += ly;
    }
  }
  if (radii == NULL) {
    return NULL;
  }
  if (wlr_box_empty(box)) {
    *box = (struct wlr_box){.x = lx, .y = ly};
    scene_node_get_size(node, &box->width, &box->height);
  }
  corners[0] = radii->top_left;
  corners[1] = radii->top_right;
  corners[2] = radii->bottom_right;
  corners[3] = radii->bottom_left;
  return node;
}

// Runs the node's in-place slots over what its subtree has drawn into the
// current target, within its corner box when it has one. Nothing runs when
// `clip` misses that rectangle, so feedback history carries over.
static void render_in_place_slots(
    struct scene_animation* animation, const struct render_data* data, int lx, int ly, const struct wlr_box* box,
    const struct wlr_box* logical_box, const pixman_region32_t* clip
) {
  if ((data->effect_capture && !data->include_capture_effects) || !animation->in_place) {
    return;
  }
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  float corners[4];
  const float* corner_radius = NULL;
  struct wlr_box shape_box = *box;
  struct wlr_box shape_logical = *logical_box;
  bool shape_known = false;
  for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
    struct fx_effect_shader* shader = animation->shaders[slot];
    if (!fx_slot_in_place(slot)
        || shader == NULL
        || shader->kind == FX_EFFECT_BACKDROP
        || shader->renderer != pass->buffer->renderer) {
      continue;
    }
    if (!shape_known) {
      struct wlr_box corner_box;
      struct wlr_scene_node* shape_node = in_place_shape(animation->node, lx, ly, corners, &corner_box);
      corner_radius = shape_node != NULL ? corners : NULL;
      if (shape_node != NULL) {
        struct wlr_box physical_corner = corner_box;
        physical_corner.x -= data->logical.x;
        physical_corner.y -= data->logical.y;
        transform_node_box(&physical_corner, data, shape_node);
        scene_presentation_bounds(shape_node, &corner_box);
        corner_box.x -= data->logical.x;
        corner_box.y -= data->logical.y;
        // The node bounds can cut edges off the corner box (a client buffer lagging a resize);
        // the scene draws those edges square, so zero the radius of every corner they touch.
        if (corner_radius != NULL) {
          if (corner_box.x < logical_box->x) {
            corners[0] = corners[3] = 0;
          }
          if (corner_box.y < logical_box->y) {
            corners[0] = corners[1] = 0;
          }
          if (corner_box.x + corner_box.width > logical_box->x + logical_box->width) {
            corners[1] = corners[2] = 0;
          }
          if (corner_box.y + corner_box.height > logical_box->y + logical_box->height) {
            corners[2] = corners[3] = 0;
          }
        }
        if (!wlr_box_intersection(&shape_logical, &corner_box, logical_box)) {
          return;
        }
        if (!wlr_box_intersection(&shape_box, &physical_corner, box)) {
          return;
        }
      }
      if (!region_touches_box(clip, &shape_box)) {
        return;
      }
      // Conservative logical bounds can have a different aspect ratio from the
      // raster rectangle. Express the mask in physical pixels on both axes.
      shape_logical.width = shape_box.width;
      shape_logical.height = shape_box.height;
      wlr_output_transform_coords(data->transform, &shape_logical.width, &shape_logical.height);
      if (corner_radius != NULL) {
        for (unsigned corner = 0; corner < 4; ++corner) {
          corners[corner] *= data->scale;
        }
      }
      shape_known = true;
    }
    struct fx_animation_parameters parameters = animation->parameters[slot];
    parameters.scale = (parameters.scale > 0.0F ? parameters.scale : 1.0F) * data->scale;
    const struct fx_effect_composite composite = {
        .shader = shader,
        .parameters = &parameters,
        .audio = data->audio,
        .box = shape_box,
        .logical_box = shape_logical,
        .transform = data->transform,
        .expand = 0,
        .capture_clip = clip,
        .output_clip = clip,
        .history = &animation->histories[slot],
        .output = data->output->output,
        .update_history =
            !data->shadow_capture && data->backdrop_group == NULL && !workspace_repeated(animation->node, data),
        .role = data->effect_capture ? 1 : 0,
        .corner_radius = corner_radius,
    };
    fx_render_pass_effect_in_place(pass, &composite);
  }
}

// Whether this frame's damage, within `clip` when set, reaches a persistent effect's drawn box.
static bool persistent_effect_damaged(
    struct scene_animation* animation, const struct render_data* data, const pixman_region32_t* clip
) {
  struct wlr_box box;
  if (!animation->persistent || !animation_effect_box(animation, data, &box)) {
    return false;
  }
  pixman_region32_t damage;
  pixman_region32_init(&damage);
  pixman_region32_intersect_rect(&damage, &data->damage, box.x, box.y, box.width, box.height);
  if (clip != NULL) {
    pixman_region32_intersect(&damage, &damage, clip);
  }
  region_subtract_effect_interior(&damage, animation, data);
  bool damaged = pixman_region32_not_empty(&damage);
  pixman_region32_fini(&damage);
  return damaged;
}

static void scene_output_damage_box_quiet(struct wlr_scene_output* scene_output, const struct wlr_box* box);

void render_animated_range(
    struct render_list_entry* entries, int high, int low, struct wlr_scene_node* stop, const struct render_data* data
) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  struct shadow_cached_capture cached = {0};
  for (int i = high; i >= low;) {
    if (excluded_from_backdrop(entries[i].node, data->backdrop_group)
        || excluded_from_backdrop(entries[i].node, data->workspace_group)) {
      i--;
      continue;
    }
    struct scene_animation* animation = outer_animation(entries[i].node, stop, pass->buffer->renderer);
    if (animation == NULL) {
      if (entries[i].node->type != WLR_SCENE_NODE_SHADOW
          || !render_animation_shadow(&entries[i], i, stop, data, &cached)) {
        scene_entry_render(&entries[i], data);
      }
      i--;
      continue;
    }
    int end = i;
    while (end > low && node_belongs_to(entries[end - 1].node, animation->node)) {
      end--;
    }
    int lx, ly;
    wlr_scene_node_coords(animation->node, &lx, &ly);
    pixman_region32_t bounds;
    pixman_region32_init(&bounds);
    scene_node_bounds(animation->node, lx, ly, &bounds);
    if (cached.texture != NULL && cached.node == animation->node) {
      pixman_region32_t clip;
      if (scene_animation_clip(animation->node, lx, ly, data, &clip)) {
        pixman_region32_intersect(&clip, &clip, &data->damage);
      } else {
        pixman_region32_copy(&clip, &data->damage);
      }
      struct wlr_box dst_box = {0};
      if (!pixman_region32_empty(&bounds)) {
        const struct wlr_box drawn_box = region_to_buffer_box(&bounds, animation_expand(animation), data);
        wlr_box_intersection(&dst_box, &drawn_box, &cached.box);
      }
      if (!wlr_box_empty(&dst_box)) {
        const struct fx_render_texture_options options = {
            .base = {
                .texture = cached.texture,
                .src_box =
                    {
                        .x = (double)(dst_box.x - cached.box.x),
                        .y = (double)(dst_box.y - cached.box.y),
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
      fx_render_pass_release_shadow_caster(pass, cached.texture);
      cached = (struct shadow_cached_capture){0};
      i = end - 1;
      continue;
    }
    struct wlr_box capture_box = {0};
    if (drag_offscreen_capture_box(animation, data, &bounds, &capture_box)
        && fx_render_pass_begin_capture(pass, &capture_box)) {
      pixman_region32_fini(&bounds);
      struct render_data capture = *data;
      capture.capture_x -= capture_box.x;
      capture.capture_y -= capture_box.y;
      capture.full_capture = true;
      pixman_region32_init_rect(&capture.damage, 0, 0, capture_box.width, capture_box.height);
      render_animated_range(entries, i, end, stop, &capture);
      pixman_region32_fini(&capture.damage);
      fx_render_pass_end_capture(pass, &capture_box, &data->damage);
      i = end - 1;
      continue;
    }
    const bool has_animation_clip = animation->output_clip_enabled && !data->shadow_capture;
    struct wlr_box output_box = {0};
    if (has_animation_clip) {
      output_box = animation->output_clip;
      output_box.x += lx - data->logical.x;
      output_box.y += ly - data->logical.y;
      transform_node_box(&output_box, data, animation->node);
    }
    pixman_region32_t ancestor_clip;
    const bool has_clip = scene_animation_clip(animation->node, lx, ly, data, &ancestor_clip);
    // A persistent slot this frame's damage misses would composite nothing and blank its history.
    const bool persistent_damaged =
        animation->persistent && persistent_effect_damaged(animation, data, has_clip ? &ancestor_clip : NULL);
    // Unchanged inputs reproduce the last result, so draw it where the damage reaches instead of capturing.
    struct fx_effect_cache_key cache_key;
    struct wlr_box cache_box;
    const bool omit_border_effect = data->shadow_capture && shadow_omits_border_effect(animation);
    bool keep_result = persistent_damaged
        && !omit_border_effect
        && pass->animation_depth == kept_border_effect_depth(data)
        && border_effect_cache_key(animation, data, &cache_key, &cache_box);
    const bool kept = keep_result && border_effect_result_matches(animation, data, &cache_key);
    if (kept) {
      if (draw_kept_border_effect(
              animation, data, &cache_key, &cache_box, has_clip ? &ancestor_clip : NULL,
              has_animation_clip ? &output_box : NULL
          )) {
        pixman_region32_fini(&bounds);
        pixman_region32_fini(&ancestor_clip);
        i = end - 1;
        continue;
      }
      // Damage expansion took the result as kept, so this capture holds only
      // the damage: keep nothing from it, and repaint the whole box next frame.
      keep_result = false;
      struct wlr_box effect_box;
      if (!data->shadow_capture && animation_effect_box(animation, data, &effect_box)) {
        scene_output_damage_box_quiet(data->output, &effect_box);
        wlr_output_schedule_frame(data->output->output);
      }
    }
    bool isolated = false;
    if (animation->isolation_group != NULL
        && data->backdrop_group == NULL
        && data->workspace_group == NULL
        && !data->shadow_capture
        && pass->has_blur) {
      isolated = fx_render_pass_begin_isolation(pass);
      if (isolated) {
        struct render_data backdrop = *data;
        backdrop.backdrop_group = animation->isolation_group;
        pixman_region32_init_rect(&backdrop.damage, 0, 0, pass->buffer->buffer->width, pass->buffer->buffer->height);
        render_background(
            data->render_pass, animation->scene, pass->buffer->buffer, &backdrop.damage, WLR_RENDER_BLEND_MODE_NONE
        );
        render_animated_range(entries, data->entry_count - 1, i + 1, NULL, &backdrop);
        pixman_region32_fini(&backdrop.damage);
        pass->isolation_content = true;
      }
    }
    const int expand = animation_expand(animation);
    struct wlr_box anim_box = {0};
    if (!pixman_region32_empty(&bounds)) {
      // Reserve scene support around nested glass without changing the shader's
      // logical box or final ink. animation_backdrop can then sample the parent
      // scene through movement, resize and overview captures.
      int support = 0, grid = 1;
      struct scene_animation* child;
      wl_list_for_each(child, &data->effects->animations, link) {
        if (node_belongs_to(child->node, animation->node)) {
          const int margin = fx_effect_shader_backdrop_support(child->shaders[FX_SLOT_WINDOW], 1.0F);
          if (margin > support) {
            support = margin;
          }
          const struct fx_effect_shader* glass = child->shaders[FX_SLOT_WINDOW];
          if (glass != NULL && glass->kind == FX_EFFECT_BACKDROP && glass->backdrop_radius > 0) {
            grid = MAX(grid, 1 << glass->backdrop_passes);
          }
        }
      }
      const struct wlr_box drawn_box = region_to_buffer_box(&bounds, expand + support, data);
      anim_box = animation_capture_box(data, animation, drawn_box, false);
      if (support > 0 && !wlr_box_empty(&anim_box)) {
        // Keep the native pyramid on the parent's texel grid: a moving capture
        // origin must not change the phase of the downsampled blur.
        const int right = MIN(pass->buffer->buffer->width, (anim_box.x + anim_box.width + grid - 1) / grid * grid);
        const int bottom = MIN(pass->buffer->buffer->height, (anim_box.y + anim_box.height + grid - 1) / grid * grid);
        anim_box.x = anim_box.x / grid * grid;
        anim_box.y = anim_box.y / grid * grid;
        anim_box.width = right - anim_box.x;
        anim_box.height = bottom - anim_box.y;
      }
    }
    // A lone border effect that never reads its input needs a capture to run in, but not its content.
    const struct wlr_box interior = animation_effect_interior(animation);
    if (!wlr_box_empty(&interior)
        && !wlr_box_empty(&anim_box)
        && !fx_effect_shader_samples_input(animation->shaders[FX_SLOT_BORDER_EFFECT])) {
      anim_box.width = 1;
      anim_box.height = 1;
    }
    bool captured[FX_ANIMATION_SLOTS] = {0};
    bool captured_any = false;
    for (int slot = FX_ANIMATION_SLOTS - 1; slot >= 0; slot--) {
      struct fx_effect_shader* shader = animation->shaders[slot];
      if (shader != NULL
          && !(
              (data->backdrop_group != NULL || data->workspace_group != NULL)
              && animation->isolation_group != NULL
              && slot == (int)animation->isolation_slot
          )
          && shader->renderer == pass->buffer->renderer
          && !fx_slot_in_place(slot)
          && !(omit_border_effect && slot == FX_SLOT_BORDER_EFFECT)
          && (persistent_damaged || !fx_slot_persistent(slot))) {
        if (!captured_any) {
          if (!wlr_box_empty(&anim_box)) {
            captured[slot] = fx_render_pass_begin_animation_box(pass, &anim_box);
          }
        } else {
          captured[slot] = fx_render_pass_begin_animation(pass);
        }
        captured_any |= captured[slot];
      }
    }
    // Without a capture to clip, the output clip limits the subtree and its in-place slots.
    struct render_data subtree_data;
    const struct render_data* subtree = data;
    bool subtree_damage_owned = false;
    if (captured_any) {
      init_capture_render_data(&subtree_data, data, &anim_box);
      subtree = &subtree_data;
      subtree_damage_owned = true;
    } else if (has_animation_clip) {
      subtree_data = *data;
      pixman_region32_init(&subtree_data.damage);
      pixman_region32_copy(&subtree_data.damage, &data->damage);
      pixman_region32_intersect_rect(
          &subtree_data.damage, &subtree_data.damage, output_box.x, output_box.y, output_box.width, output_box.height
      );
      subtree_damage_owned = true;
      subtree = &subtree_data;
    }
    render_animated_range(entries, i, end, animation->node, subtree);

    const pixman_box32_t* extents = pixman_region32_extents(&bounds);
    struct wlr_box logical_box = {
        .x = extents->x1 - data->logical.x,
        .y = extents->y1 - data->logical.y,
        .width = extents->x2 - extents->x1,
        .height = extents->y2 - extents->y1,
    };
    struct wlr_box box = logical_box;
    transform_output_box(&box, data);
    pixman_region32_t clip;
    pixman_region32_init(&clip);
    pixman_region32_copy(&clip, !captured_any && has_animation_clip ? &subtree->damage : &data->damage);
    if (has_clip) {
      pixman_region32_intersect(&clip, &clip, &ancestor_clip);
    }
    if (captured_any) {
      // Moving a window damages all of it, but its border effect fills only the ring.
      region_subtract_effect_interior(&clip, animation, data);
    }
    struct wlr_box inner_box = box;
    pixman_region32_t inner_clip;
    pixman_region32_init(&inner_clip);
    if (captured_any) {
      inner_box.x -= anim_box.x;
      inner_box.y -= anim_box.y;
      pixman_region32_copy(&inner_clip, &clip);
      pixman_region32_translate(&inner_clip, -anim_box.x, -anim_box.y);
    }
    render_in_place_slots(
        animation, captured_any ? subtree : data, lx, ly, &inner_box, &logical_box, captured_any ? &inner_clip : &clip
    );
    pixman_region32_t output_clip;
    bool has_output_clip = false;
    if (has_animation_clip) {
      pixman_region32_init(&output_clip);
      pixman_region32_copy(&output_clip, &clip);
      pixman_region32_intersect_rect(
          &output_clip, &output_clip, output_box.x, output_box.y, output_box.width, output_box.height
      );
      has_output_clip = true;
    }
    int final_slot = -1;
    for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
      if (captured[slot]) {
        final_slot = (int)slot;
      }
    }
    if (data->capture_exclusion && data->effect_capture && animation->light != NULL) {
      struct scene_light* light = animation->light;
      if (light->capture_cache == NULL || light->capture_cache->renderer != pass->buffer->renderer) {
        fx_effect_light_cache_destroy(light->capture_cache);
        light->capture_cache = fx_effect_light_cache_create(pass->buffer->renderer);
        if (light->capture_cache == NULL) {
          pass->animation_failed = true;
        }
      }
    }
    for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
      if (captured[slot]) {
        const bool outer = (int)slot == final_slot;
        const pixman_region32_t* slot_clip = outer ? &clip : &inner_clip;
        const pixman_region32_t* composite_clip = outer && has_output_clip ? &output_clip : slot_clip;
        struct fx_effect_geometry geometry;
        const bool has_geometry = slot == FX_SLOT_BORDER_EFFECT
            && fx_effect_shader_kind(animation->shaders[slot]) == FX_EFFECT_BORDER
            && scene_border_geometry(animation->node, lx, ly, data, &box, &geometry);
        const struct fx_effect_composite composite = {
            .shader = animation->shaders[slot],
            .parameters = &animation->parameters[slot],
            .audio = data->audio,
            .box = outer ? box : inner_box,
            .logical_box = logical_box,
            .transform = data->transform,
            .expand = expand,
            .capture_clip = slot_clip,
            .output_clip = composite_clip,
            .history = &animation->histories[slot],
            .output = data->output->output,
            .update_history =
                !data->shadow_capture && data->backdrop_group == NULL && !workspace_repeated(animation->node, data),
            .geometry = has_geometry ? &geometry : NULL,
            .light = slot == FX_SLOT_BORDER_EFFECT && border_effect_emits_light(animation, data)
                ? border_effect_light_cache(animation, data)
                : NULL,
            .role = data->effect_capture ? 1 : 0,
            .cache = slot == FX_SLOT_BORDER_EFFECT && keep_result ? &cache_key : NULL,
            .cache_complete = slot == FX_SLOT_BORDER_EFFECT
                && keep_result
                && outer
                && !data->shadow_capture
                && kept_result_complete(
                                  animation, data, &cache_key, &cache_box, slot_clip, has_clip ? &ancestor_clip : NULL,
                                  has_animation_clip ? &output_box : NULL
                ),
        };
        fx_render_pass_end_effect(pass, &composite);
      }
    }
    if (isolated && !captured_any) {
      fx_render_pass_cancel_isolation(pass);
    }
    pixman_region32_fini(&bounds);
    pixman_region32_fini(&ancestor_clip);
    pixman_region32_fini(&inner_clip);
    if (has_output_clip) {
      pixman_region32_fini(&output_clip);
    }
    pixman_region32_fini(&clip);
    if (subtree_damage_owned) {
      pixman_region32_fini(&subtree_data.damage);
    }
    i = end - 1;
  }
  if (cached.texture != NULL) {
    fx_render_pass_release_shadow_caster(pass, cached.texture);
  }
}

// Adds `box` (buffer coordinates) to the output's damage without scheduling a
// frame: this runs inside build_state, where a schedule would loop.
static void scene_output_damage_box_quiet(struct wlr_scene_output* scene_output, const struct wlr_box* box) {
  pixman_region32_t damage;
  pixman_region32_init_rect(&damage, box->x, box->y, box->width, box->height);
  pixman_region32_intersect_rect(&damage, &damage, 0, 0, scene_output->output->width, scene_output->output->height);
  wlr_damage_ring_add(&scene_output->damage_ring, &damage);
  pixman_region32_union(&scene_output->pending_commit_damage, &scene_output->pending_commit_damage, &damage);
  pixman_region32_fini(&damage);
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

// The drawn box of an effect in buffer coordinates: node bounds plus expand.
bool animation_effect_box(struct scene_animation* animation, const struct render_data* data, struct wlr_box* box) {
  int lx, ly;
  if (!wlr_scene_node_coords(animation->node, &lx, &ly)) {
    return false;
  }
  pixman_region32_t bounds;
  pixman_region32_init(&bounds);
  scene_node_bounds(animation->node, lx, ly, &bounds);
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

// Adds the parts of `box` a border effect can draw to `damage` when the region
// touches them without covering them. Returns true only on real growth.
static bool damage_grow_to_effect(
    struct wlr_scene_output* scene_output, pixman_region32_t* damage, const struct scene_animation* animation,
    const struct render_data* data, const struct wlr_box* box, bool commit
) {
  pixman_region32_t drawn, missing, touched;
  pixman_region32_init_rect(&drawn, box->x, box->y, box->width, box->height);
  region_subtract_effect_interior(&drawn, animation, data);
  pixman_region32_init(&missing);
  pixman_region32_init(&touched);
  pixman_region32_intersect(&touched, &drawn, damage);
  pixman_region32_subtract(&missing, &drawn, damage);
  const bool grew = !pixman_region32_empty(&touched) && !pixman_region32_empty(&missing);
  if (grew) {
    pixman_region32_union(damage, damage, &drawn);
    if (commit) {
      int count;
      const pixman_box32_t* rects = pixman_region32_rectangles(&drawn, &count);
      for (int i = 0; i < count; i++) {
        const struct wlr_box part = {rects[i].x1, rects[i].y1, rects[i].x2 - rects[i].x1, rects[i].y2 - rects[i].y1};
        scene_output_damage_box_quiet(scene_output, &part);
      }
    }
  }
  pixman_region32_fini(&touched);
  pixman_region32_fini(&missing);
  pixman_region32_fini(&drawn);
  return grew;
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

// A cast shadow follows what its source draws, so damage to the source also changes the shadow it casts: the
// damage at the shadow's offset, as far as the blur spreads it. `damage` is the output's commit damage.
static bool damage_cast_shadows(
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
  pixman_region32_subtract(&cast, &cast, damage);
  const bool grew = pixman_region32_not_empty(&cast);
  if (grew) {
    pixman_region32_union(damage, damage, &cast);
    wlr_damage_ring_add(&scene_output->damage_ring, &cast);
  }
  pixman_region32_fini(&cast);
  return grew;
}

// Grows `damage` to cover every persistent effect box and output effect box
// it touches, and repeats until nothing grows: covering one box can reach
// another. A program may read any texel of its box, and its input only holds
// this frame's pixels where they were damaged. With `commit` the growth also
// reaches the damage ring and the commit damage.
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
            grew |= damage_grow_to_effect(scene_output, damage, animation, data, &box, commit);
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

const void* workspace_group(struct wlr_scene_node* node) {
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    struct scene_animation* animation = scene_animation_get(node);
    if (animation != NULL && animation->isolation_group != NULL) {
      return animation->isolation_group;
    }
  }
  return NULL;
}

// Shared content renders into both workspace captures, but only the first may emit sampling events and advance
// feedback, so each happens once per output composition.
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

// Each capture renders the complete scene with the other workspace filtered out, so shared strata keep their native
// stacking. Capture never moves or enables scene nodes.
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
