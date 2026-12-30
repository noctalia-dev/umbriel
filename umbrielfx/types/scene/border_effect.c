#include "types/scene/border_effect.h"

#include "render/fx_renderer/fx_renderer.h"
#include "types/scene/cast_shadow.h"
#include "types/scene/effect_damage.h"
#include "types/scene/effects.h"
#include "types/scene/presentation.h"
#include "types/scene/render_animation.h"
#include "types/scene/workspace_render.h"
#include "types/wlr_scene.h"
#include "umbrielfx/render/pass.h"
#include "umbrielfx/types/scene/border.h"

#include <wlr/util/transform.h>

bool scene_border_geometry(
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

struct fx_effect_light_cache*
border_effect_light(const struct scene_animation* animation, const struct render_data* data) {
  if (!border_effect_emits_light(animation, data)) {
    return NULL;
  }
  return data->effect_capture ? animation->light->capture_cache : animation->light->cache;
}

void border_effect_prepare_capture_light(struct scene_animation* animation, const struct render_data* data) {
  struct scene_light* light = animation->light;
  if (!data->capture_exclusion || !data->effect_capture || light == NULL) {
    return;
  }
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  if (light->capture_cache == NULL || light->capture_cache->renderer != pass->buffer->renderer) {
    fx_effect_light_cache_destroy(light->capture_cache);
    light->capture_cache = fx_effect_light_cache_create(pass->buffer->renderer);
    if (light->capture_cache == NULL) {
      pass->animation_failed = true;
    }
  }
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
  scene_node_exact_bounds(animation->node, lx, ly, &bounds);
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
  // A composite that would emit without a cache keeps no result.
  struct fx_effect_light_cache* light = border_effect_light(animation, data);
  if (light == NULL && border_effect_emits_light(animation, data)) {
    return false;
  }
  const struct fx_gles_render_pass* pass = data->render_pass != NULL ? fx_get_render_pass(data->render_pass) : NULL;
  const struct fx_effect_composite composite = {
      .history = &animation->histories[FX_SLOT_BORDER_EFFECT],
      .output = data->output->output,
      .role = data->effect_capture ? 1 : 0,
      .cache = key,
      .light = light,
  };
  return fx_effect_cache_matches(&composite, animation->shaders[FX_SLOT_BORDER_EFFECT]->renderer, pass);
}

bool border_effect_kept(struct scene_animation* animation, const struct render_data* data) {
  struct fx_effect_cache_key key;
  struct wlr_box box;
  const struct fx_gles_render_pass* pass = data->render_pass != NULL ? fx_get_render_pass(data->render_pass) : NULL;
  return (pass == NULL || pass->animation_depth == kept_border_effect_depth(data))
      && border_effect_cache_key(animation, data, &key, &box)
      && border_effect_result_matches(animation, data, &key);
}

// Draws the kept result where this frame's damage reaches it, clipped like
// the composite it replaces. False when drawing failed.
static bool draw_border_effect_result(
    const struct animated_subtree* subtree, const struct render_data* data, const struct kept_border_effect* kept
) {
  struct scene_animation* animation = subtree->animation;
  const struct fx_effect_cache_key* key = &kept->key;
  pixman_region32_t clip;
  pixman_region32_init(&clip);
  pixman_region32_copy(&clip, &data->damage);
  animated_subtree_clip(subtree, &clip);
  const struct fx_effect_composite composite = {
      .shader = animation->shaders[FX_SLOT_BORDER_EFFECT],
      .parameters = &animation->parameters[FX_SLOT_BORDER_EFFECT],
      .box = kept->box,
      .logical_box = key->logical_box,
      .transform = data->transform,
      .expand = key->expand,
      .output_clip = &clip,
      .history = &animation->histories[FX_SLOT_BORDER_EFFECT],
      .output = data->output->output,
      .light = border_effect_light(animation, data),
      .role = data->effect_capture ? 1 : 0,
      .cache = key,
  };
  const bool drawn = fx_render_pass_draw_effect_cache(fx_get_render_pass(data->render_pass), &composite);
  pixman_region32_fini(&clip);
  return drawn;
}

bool draw_kept_border_effect(
    const struct animated_subtree* subtree, const struct render_data* data, struct kept_border_effect* kept
) {
  struct scene_animation* animation = subtree->animation;
  const struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  kept->keep = subtree->persistent_damaged
      && !(data->shadow_capture && shadow_omits_border_effect(animation))
      && pass->animation_depth == kept_border_effect_depth(data)
      && border_effect_cache_key(animation, data, &kept->key, &kept->box);
  if (!kept->keep || !border_effect_result_matches(animation, data, &kept->key)) {
    return false;
  }
  if (draw_border_effect_result(subtree, data, kept)) {
    return true;
  }
  // Damage expansion took the result as kept, so this capture holds only
  // the damage: keep nothing from it, and repaint the whole box next frame.
  kept->keep = false;
  struct wlr_box effect_box;
  if (!data->shadow_capture && animation_effect_box(animation, data, &effect_box)) {
    scene_output_damage_box_quiet(data->output, &effect_box);
    wlr_output_schedule_frame(data->output->output);
  }
  return false;
}

bool kept_result_complete(
    const struct animated_subtree* subtree, const struct render_data* data, const struct kept_border_effect* kept,
    const pixman_region32_t* clip
) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  struct wlr_box drawn = fx_effect_composite_drawn_box(&kept->box, &kept->key.logical_box, kept->key.expand);
  pixman_region32_t missing;
  pixman_region32_init_rect(&missing, drawn.x, drawn.y, drawn.width, drawn.height);
  pixman_region32_intersect_rect(&missing, &missing, 0, 0, pass->buffer->buffer->width, pass->buffer->buffer->height);
  animated_subtree_clip(subtree, &missing);
  pixman_region32_subtract(&missing, &missing, clip);
  const bool complete = pixman_region32_empty(&missing);
  pixman_region32_fini(&missing);
  return complete;
}
