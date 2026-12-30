#include "types/scene/render_animation.h"

#include "render/fx_renderer/effect.h"
#include "render/fx_renderer/fx_renderer.h"
#include "types/scene/background.h"
#include "types/scene/border_effect.h"
#include "types/scene/capture_box.h"
#include "types/scene/cast_shadow.h"
#include "types/scene/clip.h"
#include "types/scene/effect_damage.h"
#include "types/scene/effects.h"
#include "types/scene/in_place_effects.h"
#include "types/scene/presentation.h"
#include "types/scene/workspace_render.h"
#include "types/wlr_scene.h"
#include "umbrielfx/render/pass.h"

#include <pixman.h>
#include <sys/param.h>

struct scene_animation*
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

bool scene_animation_clip(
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
  bool damaged = pixman_region32_not_empty(&damage);
  pixman_region32_fini(&damage);
  return damaged;
}

static void animated_subtree_init(
    struct animated_subtree* subtree, struct scene_animation* animation, const struct render_data* data
) {
  *subtree = (struct animated_subtree){.animation = animation};
  wlr_scene_node_coords(animation->node, &subtree->x, &subtree->y);
  pixman_region32_init(&subtree->bounds);
  scene_node_exact_bounds(animation->node, subtree->x, subtree->y, &subtree->bounds);
  subtree->has_ancestor_clip =
      scene_animation_clip(animation->node, subtree->x, subtree->y, data, &subtree->ancestor_clip);
  subtree->has_output_clip = animation->output_clip_enabled && !data->shadow_capture;
  if (subtree->has_output_clip) {
    subtree->output_clip = animation->output_clip;
    subtree->output_clip.x += subtree->x - data->logical.x;
    subtree->output_clip.y += subtree->y - data->logical.y;
    transform_node_box(&subtree->output_clip, data, animation->node);
  }
  subtree->persistent_damaged = animation->persistent
      && persistent_effect_damaged(animation, data, subtree->has_ancestor_clip ? &subtree->ancestor_clip : NULL);
}

static void animated_subtree_finish(struct animated_subtree* subtree) {
  pixman_region32_fini(&subtree->bounds);
  pixman_region32_fini(&subtree->ancestor_clip);
}

void animated_subtree_clip(const struct animated_subtree* subtree, pixman_region32_t* region) {
  if (subtree->has_ancestor_clip) {
    pixman_region32_intersect(region, region, &subtree->ancestor_clip);
  }
  if (subtree->has_output_clip) {
    const struct wlr_box* box = &subtree->output_clip;
    pixman_region32_intersect_rect(region, region, box->x, box->y, box->width, box->height);
  }
}

// Draws the scene beneath an isolated subtree, without other groups, into a capture its effects blend over. False
// when the subtree needs none.
static bool begin_isolated_backdrop(
    struct render_list_entry* entries, int below, const struct scene_animation* animation,
    const struct render_data* data
) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  if (animation->isolation_group == NULL
      || data->backdrop_group != NULL
      || data->workspace_group != NULL
      || data->shadow_capture
      || !pass->has_blur
      || !fx_render_pass_begin_isolation(pass)) {
    return false;
  }
  struct render_data backdrop = *data;
  backdrop.backdrop_group = animation->isolation_group;
  pixman_region32_init_rect(&backdrop.damage, 0, 0, pass->buffer->buffer->width, pass->buffer->buffer->height);
  render_background(
      data->render_pass, animation->scene, pass->buffer->buffer, &backdrop.damage, WLR_RENDER_BLEND_MODE_NONE
  );
  render_animated_range(entries, data->entry_count - 1, below, NULL, &backdrop);
  pixman_region32_fini(&backdrop.damage);
  pass->isolation_content = true;
  return true;
}

// The box the subtree's effects capture, empty when it draws nothing in the target.
static struct wlr_box subtree_capture_box(const struct animated_subtree* subtree, const struct render_data* data) {
  if (pixman_region32_empty(&subtree->bounds)) {
    return (struct wlr_box){0};
  }
  // Reserve scene support around nested glass without changing the shader's
  // logical box or final ink. The blur can then sample the parent scene
  // through movement, resize and overview captures.
  int support = 0, grid = 1;
  struct scene_animation* child;
  wl_list_for_each(child, &data->effects->animations, link) {
    if (node_belongs_to(child->node, subtree->animation->node)) {
      const struct fx_effect_shader* glass = child->shaders[FX_SLOT_WINDOW];
      support = MAX(support, fx_effect_shader_backdrop_support(glass, 1.0F));
      if (glass != NULL && glass->kind == FX_EFFECT_BACKDROP && glass->backdrop_radius > 0) {
        grid = MAX(grid, 1 << glass->backdrop_passes);
      }
    }
  }
  const struct wlr_box drawn_box =
      region_to_buffer_box(&subtree->bounds, animation_expand(subtree->animation) + support, data);
  struct wlr_box box = animation_capture_box(data, subtree->animation, drawn_box, false);
  if (support > 0 && !wlr_box_empty(&box)) {
    // Keep the native pyramid on the parent's texel grid: a moving capture
    // origin must not change the phase of the downsampled blur.
    const struct wlr_buffer* target = fx_get_render_pass(data->render_pass)->buffer->buffer;
    const int right = MIN(target->width, (box.x + box.width + grid - 1) / grid * grid);
    const int bottom = MIN(target->height, (box.y + box.height + grid - 1) / grid * grid);
    box.x = box.x / grid * grid;
    box.y = box.y / grid * grid;
    box.width = right - box.x;
    box.height = bottom - box.y;
  }
  return box;
}

// Opens a capture for every slot this pass composites, the first over `box`. Returns whether any opened.
static bool begin_slot_captures(
    const struct animated_subtree* subtree, const struct render_data* data, const struct wlr_box* box,
    bool captured[static FX_ANIMATION_SLOTS]
) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  const struct scene_animation* animation = subtree->animation;
  const bool omit_border_effect = data->shadow_capture && shadow_omits_border_effect(animation);
  const bool omit_isolated =
      (data->backdrop_group != NULL || data->workspace_group != NULL) && animation->isolation_group != NULL;
  bool captured_any = false;
  for (int slot = FX_ANIMATION_SLOTS - 1; slot >= 0; slot--) {
    const struct fx_effect_shader* shader = animation->shaders[slot];
    if (shader == NULL
        || shader->renderer != pass->buffer->renderer
        || fx_slot_in_place(slot)
        || (omit_isolated && slot == (int)animation->isolation_slot)
        || (omit_border_effect && slot == FX_SLOT_BORDER_EFFECT)
        || (fx_slot_persistent(slot) && !subtree->persistent_damaged)) {
      continue;
    }
    if (captured_any) {
      captured[slot] = fx_render_pass_begin_animation(pass);
    } else if (!wlr_box_empty(box)) {
      captured[slot] = fx_render_pass_begin_animation_box(pass, box);
    }
    captured_any |= captured[slot];
  }
  return captured_any;
}

// Draws a dragged subtree that reaches past the target into a capture of its whole box first.
static bool render_offscreen_drag(
    struct render_list_entry* entries, int high, int low, struct wlr_scene_node* stop,
    const struct animated_subtree* subtree, const struct render_data* data
) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  struct wlr_box capture_box = {0};
  if (!drag_offscreen_capture_box(subtree->animation, data, &subtree->bounds, &capture_box)
      || !fx_render_pass_begin_capture(pass, &capture_box)) {
    return false;
  }
  struct render_data capture = *data;
  capture.capture_x -= capture_box.x;
  capture.capture_y -= capture_box.y;
  capture.full_capture = true;
  pixman_region32_init_rect(&capture.damage, 0, 0, capture_box.width, capture_box.height);
  render_animated_range(entries, high, low, stop, &capture);
  pixman_region32_fini(&capture.damage);
  fx_render_pass_end_capture(pass, &capture_box, &data->damage);
  return true;
}

// Where a subtree's effects composite: into the parent target, and into the captures opened inside it.
struct slot_target {
  struct wlr_box box;
  pixman_region32_t clip;
};

// Composites the captured slots innermost first. The outermost draws into `outer`, the others into `inner`.
static void composite_slots(
    const struct animated_subtree* subtree, const struct render_data* data,
    const bool captured[static FX_ANIMATION_SLOTS], const struct slot_target* outer, const struct slot_target* inner,
    const struct kept_border_effect* kept
) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  struct scene_animation* animation = subtree->animation;
  const pixman_box32_t* extents = pixman_region32_extents(&subtree->bounds);
  const struct wlr_box logical_box = {
      .x = extents->x1 - data->logical.x,
      .y = extents->y1 - data->logical.y,
      .width = extents->x2 - extents->x1,
      .height = extents->y2 - extents->y1,
  };
  pixman_region32_t output_clip;
  pixman_region32_init(&output_clip);
  pixman_region32_copy(&output_clip, &outer->clip);
  if (subtree->has_output_clip) {
    const struct wlr_box* box = &subtree->output_clip;
    pixman_region32_intersect_rect(&output_clip, &output_clip, box->x, box->y, box->width, box->height);
  }
  unsigned last = 0;
  for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
    last = captured[slot] ? slot : last;
  }
  border_effect_prepare_capture_light(animation, data);
  for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
    if (!captured[slot]) {
      continue;
    }
    const bool outermost = slot == last;
    const bool border = slot == FX_SLOT_BORDER_EFFECT;
    const struct slot_target* target = outermost ? outer : inner;
    struct fx_effect_geometry geometry;
    const bool has_geometry = border
        && fx_effect_shader_kind(animation->shaders[slot]) == FX_EFFECT_BORDER
        && scene_border_geometry(animation->node, subtree->x, subtree->y, data, &outer->box, &geometry);
    const struct fx_effect_composite composite = {
        .shader = animation->shaders[slot],
        .parameters = &animation->parameters[slot],
        .audio = data->audio,
        .box = target->box,
        .logical_box = logical_box,
        .transform = data->transform,
        .expand = animation_expand(animation),
        .capture_clip = &target->clip,
        .output_clip = outermost ? &output_clip : &target->clip,
        .history = &animation->histories[slot],
        .output = data->output->output,
        .update_history =
            !data->shadow_capture && data->backdrop_group == NULL && !workspace_repeated(animation->node, data),
        .geometry = has_geometry ? &geometry : NULL,
        .light = border ? border_effect_light(animation, data) : NULL,
        .role = data->effect_capture ? 1 : 0,
        .cache = border && kept->keep ? &kept->key : NULL,
        .cache_complete = border
            && kept->keep
            && outermost
            && !data->shadow_capture
            && kept_result_complete(subtree, data, kept, &target->clip),
    };
    fx_render_pass_end_effect(pass, &composite);
  }
  pixman_region32_fini(&output_clip);
}

// Draws the entries under one animated node through its slots.
static void render_animated_subtree(
    struct render_list_entry* entries, int high, int low, struct wlr_scene_node* stop,
    const struct animated_subtree* subtree, const struct render_data* data
) {
  // Unchanged inputs reproduce the last result, so draw it where the damage reaches instead of capturing.
  struct kept_border_effect kept;
  if (render_offscreen_drag(entries, high, low, stop, subtree, data) || draw_kept_border_effect(subtree, data, &kept)) {
    return;
  }
  struct scene_animation* animation = subtree->animation;
  const bool isolated = begin_isolated_backdrop(entries, high + 1, animation, data);
  const struct wlr_box capture_box = subtree_capture_box(subtree, data);
  bool captured[FX_ANIMATION_SLOTS] = {0};
  const bool captured_any = begin_slot_captures(subtree, data, &capture_box, captured);

  struct render_data content;
  const struct render_data* drawn = data;
  if (captured_any) {
    init_capture_render_data(&content, data, &capture_box);
    drawn = &content;
  } else if (subtree->has_output_clip) {
    // Without a capture to clip, the output clip limits the subtree and its in-place slots.
    const struct wlr_box* box = &subtree->output_clip;
    content = *data;
    pixman_region32_init(&content.damage);
    pixman_region32_intersect_rect(&content.damage, &data->damage, box->x, box->y, box->width, box->height);
    drawn = &content;
  }
  render_animated_range(entries, high, low, animation->node, drawn);

  const pixman_box32_t* extents = pixman_region32_extents(&subtree->bounds);
  const struct wlr_box logical_box = {
      .x = extents->x1 - data->logical.x,
      .y = extents->y1 - data->logical.y,
      .width = extents->x2 - extents->x1,
      .height = extents->y2 - extents->y1,
  };
  struct slot_target outer = {.box = logical_box};
  transform_output_box(&outer.box, data);
  pixman_region32_init(&outer.clip);
  pixman_region32_copy(&outer.clip, captured_any ? &data->damage : &drawn->damage);
  if (subtree->has_ancestor_clip) {
    pixman_region32_intersect(&outer.clip, &outer.clip, &subtree->ancestor_clip);
  }
  if (captured_any) {
    struct slot_target inner = {.box = outer.box};
    inner.box.x -= capture_box.x;
    inner.box.y -= capture_box.y;
    pixman_region32_init(&inner.clip);
    pixman_region32_copy(&inner.clip, &outer.clip);
    pixman_region32_translate(&inner.clip, -capture_box.x, -capture_box.y);
    render_in_place_slots(subtree, drawn, &inner.box, &logical_box, &inner.clip);
    composite_slots(subtree, data, captured, &outer, &inner, &kept);
    pixman_region32_fini(&inner.clip);
  } else {
    render_in_place_slots(subtree, data, &outer.box, &logical_box, &outer.clip);
    if (isolated) {
      fx_render_pass_cancel_isolation(fx_get_render_pass(data->render_pass));
    }
  }
  pixman_region32_fini(&outer.clip);
  if (drawn != data) {
    pixman_region32_fini(&content.damage);
  }
}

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
    if (cached.texture != NULL && cached.node == animation->node) {
      draw_cached_caster(&cached, animation, data);
    } else {
      struct animated_subtree subtree;
      animated_subtree_init(&subtree, animation, data);
      render_animated_subtree(entries, i, end, stop, &subtree, data);
      animated_subtree_finish(&subtree);
    }
    i = end - 1;
  }
  if (cached.texture != NULL) {
    fx_render_pass_release_shadow_caster(pass, cached.texture);
  }
}
