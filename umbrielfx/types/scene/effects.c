#include "types/scene/effects.h"

#include "render/fx_renderer/fx_renderer.h"
#include "types/scene/output_effects.h"
#include "types/scene/render.h"
#include "types/scene/update.h"
#include "types/wlr_scene.h"
#include "umbrielfx/types/scene_capture.h"
#include "umbrielfx/types/wlr_scene.h"
#include "util/array.h"

#include <assert.h>
#include <math.h>
#include <pixman.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/util/region.h>

static void scene_effects_destroy(struct wlr_addon* addon) {
  struct scene_effects* effects = wl_container_of(addon, effects, addon);
  // Frames of a scene without effect state neither save nor release captures.
  struct wlr_scene_output* output;
  wl_list_for_each(output, &effects->scene->outputs, link) { output_effects_release_capture(output); }
  // Scene teardown finishes the root's addons before destroying descendants
  // that still carry slots; they leave an empty list of their own.
  struct scene_animation *animation, *tmp;
  wl_list_for_each_safe(animation, tmp, &effects->animations, link) {
    wl_list_remove(&animation->link);
    wl_list_init(&animation->link);
  }
  if (effects->light_layer != NULL) {
    wl_list_remove(&effects->light_layer_destroy.link);
  }
  wlr_addon_finish(addon);
  free(effects);
}

static const struct wlr_addon_interface scene_effects_impl = {
    .name = "scene_effects",
    .destroy = scene_effects_destroy,
};

struct scene_effects* scene_effects_get(struct wlr_scene* scene, bool create) {
  struct wlr_addon* addon = wlr_addon_find(&scene->tree.node.addons, &scene_effects_impl, &scene_effects_impl);
  if (addon != NULL) {
    struct scene_effects* effects = wl_container_of(addon, effects, addon);
    return effects;
  }
  if (!create) {
    return NULL;
  }
  struct scene_effects* effects = calloc(1, sizeof(*effects));
  if (effects == NULL) {
    return NULL;
  }
  effects->scene = scene;
  wl_list_init(&effects->animations);
  wlr_addon_init(&effects->addon, &scene->tree.node.addons, &scene_effects_impl, &scene_effects_impl);
  return effects;
}

static bool slot_bounded(unsigned slot, const struct fx_effect_shader* shader) {
  return !fx_slot_persistent(slot)
      && shader != NULL
      && (shader->bounded || (!fx_slot_expands(slot) && shader->shape_preserving));
}

static void scene_animation_classify(struct scene_animation* animation) {
  animation->transient = false;
  animation->persistent = false;
  animation->in_place = false;
  bool bounded = false;
  bool bounded_full_damage = false;
  for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
    const struct fx_effect_shader* shader = animation->shaders[slot];
    if (shader == NULL) {
      continue;
    }
    if (fx_slot_persistent(slot)) {
      animation->persistent = true;
    } else if (slot_bounded(slot, shader)) {
      bounded = true;
      bounded_full_damage |= fx_slot_expands(slot) || !shader->shape_preserving;
    } else {
      animation->transient = true;
    }
    animation->in_place |= fx_slot_in_place(slot);
  }
  animation->bounded = bounded && !animation->transient;
  animation->full_damage_box = animation->persistent || (animation->bounded && bounded_full_damage);
}

static void scene_effects_recount(struct scene_effects* effects) {
  effects->transient = 0;
  effects->persistent = 0;
  effects->backdrop = 0;
  effects->bounded = 0;
  struct scene_animation* animation;
  wl_list_for_each(animation, &effects->animations, link) {
    effects->transient += animation->transient;
    effects->persistent += animation->persistent;
    effects->backdrop +=
        animation->shaders[FX_SLOT_WINDOW] != NULL && animation->shaders[FX_SLOT_WINDOW]->kind == FX_EFFECT_BACKDROP;
    effects->bounded += animation->bounded;
  }
}

static bool node_within(struct wlr_scene_node* node, const struct wlr_scene_node* ancestor) {
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    if (node == ancestor) {
      return true;
    }
  }
  return false;
}

void scene_effects_note_update(struct wlr_scene_node* changed) {
  struct scene_effects* effects = scene_effects_get(scene_node_get_root(changed), false);
  if (effects == NULL || (effects->persistent == 0 && effects->bounded == 0)) {
    return;
  }
  // A subtree update changes what the program captures; an ancestor update
  // can move, clip, or transform it.
  struct scene_animation* animation;
  wl_list_for_each(animation, &effects->animations, link) {
    if (animation->persistent && (node_within(changed, animation->node) || node_within(animation->node, changed))) {
      animation->content_serial = ++effects->content_clock;
    }
  }
  struct wlr_scene* scene = effects->scene;
  struct animation_shadow* shadow;
  wl_list_for_each(shadow, &scene->cast_shadows, link) {
    if (shadow->source != NULL && (node_within(changed, shadow->source) || node_within(shadow->source, changed))) {
      shadow->source_serial = ++scene->cast_shadow_clock;
    }
  }
}

void scene_effects_drop_results(struct scene_effects* effects, struct wlr_output* output) {
  struct scene_animation* animation;
  wl_list_for_each(animation, &effects->animations, link) {
    fx_animation_history_drop_results(&animation->histories[FX_SLOT_BORDER_EFFECT], output);
  }
}

void scene_effects_drop_unlisted_results(
    struct scene_effects* effects, struct wlr_output* output, const struct render_list_entry* entries, int count
) {
  struct scene_animation* animation;
  wl_list_for_each(animation, &effects->animations, link) {
    struct fx_animation_history* history = &animation->histories[FX_SLOT_BORDER_EFFECT];
    if (!fx_animation_history_has_results(history, output)) {
      continue;
    }
    bool listed = false;
    for (int i = 0; i < count && !listed; i++) {
      listed = node_within(entries[i].node, animation->node);
    }
    if (!listed) {
      fx_animation_history_drop_results(history, output);
    }
  }
}

int animation_expand_excluding(const struct scene_animation* animation, unsigned excluded_slot) {
  int expand = 0;
  for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
    if (slot != excluded_slot
        && animation->shaders[slot] != NULL
        && fx_slot_expands(slot)
        && animation->parameters[slot].expand > expand) {
      expand = animation->parameters[slot].expand;
    }
  }
  return expand;
}

int animation_expand(const struct scene_animation* animation) {
  return animation_expand_excluding(animation, FX_ANIMATION_SLOTS);
}

static void animation_shadow_destroy(struct wlr_addon* addon) {
  struct animation_shadow* shadow = wl_container_of(addon, shadow, addon);
  if (shadow->source != NULL) {
    wl_list_remove(&shadow->source_destroy.link);
  }
  wl_list_remove(&shadow->link);
  wlr_addon_finish(addon);
  free(shadow);
}

static const struct wlr_addon_interface animation_shadow_impl = {
    .name = "animation_shadow",
    .destroy = animation_shadow_destroy,
};

struct animation_shadow* animation_shadow_get(struct wlr_scene_node* node) {
  struct wlr_addon* addon = wlr_addon_find(&node->addons, &animation_shadow_impl, &animation_shadow_impl);
  if (addon == NULL) {
    return NULL;
  }
  struct animation_shadow* shadow = wl_container_of(addon, shadow, addon);
  return shadow;
}

static void animation_shadow_source_destroy(struct wl_listener* listener, void* data) {
  struct animation_shadow* shadow = wl_container_of(listener, shadow, source_destroy);
  wl_list_remove(&shadow->source_destroy.link);
  shadow->source = NULL;
  wlr_scene_node_set_enabled(&shadow->shadow->node, false);
}

void wlr_scene_shadow_set_animation_source(
    struct wlr_scene_shadow* node, struct wlr_scene_node* source, const float color[4]
) {
  if (source != NULL) {
    (void)umbrielfx_scene_node_share_capture_policy(&node->node, source);
  }
  struct animation_shadow* shadow = animation_shadow_get(&node->node);
  if (shadow != NULL && shadow->source == source && source != NULL) {
    memcpy(shadow->color, color, sizeof(shadow->color));
    return;
  }
  if (shadow != NULL) {
    animation_shadow_destroy(&shadow->addon);
  }
  if (source == NULL) {
    return;
  }
  shadow = calloc(1, sizeof(*shadow));
  if (shadow == NULL) {
    return;
  }
  shadow->source = source;
  shadow->shadow = node;
  memcpy(shadow->color, color, sizeof(shadow->color));
  shadow->source_destroy.notify = animation_shadow_source_destroy;
  wl_signal_add(&source->events.destroy, &shadow->source_destroy);
  wlr_addon_init(&shadow->addon, &node->node.addons, &animation_shadow_impl, &animation_shadow_impl);
  struct wlr_scene* scene = scene_node_get_root(&node->node);
  shadow->source_serial = ++scene->cast_shadow_clock;
  wl_list_insert(&scene->cast_shadows, &shadow->link);
}

static void scene_light_destroy(struct wlr_addon* addon) {
  struct scene_light* light = wl_container_of(addon, light, addon);
  if (light->source != NULL) {
    light->source->light = NULL;
  }
  fx_effect_light_cache_destroy(light->cache);
  fx_effect_light_cache_destroy(light->capture_cache);
  wlr_addon_finish(addon);
  free(light);
}

static const struct wlr_addon_interface scene_light_impl = {
    .name = "scene_effect_light",
    .destroy = scene_light_destroy,
};

struct scene_light* scene_light_from_node(struct wlr_scene_node* node) {
  struct wlr_addon* addon = wlr_addon_find(&node->addons, &scene_light_impl, &scene_light_impl);
  if (addon == NULL) {
    return NULL;
  }
  struct scene_light* light = wl_container_of(addon, light, addon);
  return light;
}

static void scene_light_remove(struct scene_animation* animation) {
  if (animation->light != NULL) {
    struct wlr_scene_rect* rect = animation->light->rect;
    animation->light->source = NULL;
    animation->light = NULL;
    wlr_scene_node_destroy(&rect->node); // destroys the addon with it
  }
}

static void scene_animation_destroy(struct wlr_addon* addon) {
  struct scene_animation* animation = wl_container_of(addon, animation, addon);
  scene_light_remove(animation);
  for (unsigned i = 0; i < FX_ANIMATION_SLOTS; i++) {
    fx_effect_shader_unref(animation->shaders[i]);
    fx_animation_history_finish(&animation->histories[i]);
  }
  wl_list_remove(&animation->link);
  struct scene_effects* effects = scene_effects_get(animation->scene, false);
  if (effects != NULL) {
    scene_effects_recount(effects);
    if (wl_list_empty(&effects->animations) && effects->light_layer == NULL) {
      scene_effects_destroy(&effects->addon);
    }
  }
  wlr_addon_finish(addon);
  free(animation);
}

static const struct wlr_addon_interface scene_animation_impl = {
    .name = "scene_animation",
    .destroy = scene_animation_destroy,
};

struct scene_animation* scene_animation_get(struct wlr_scene_node* node) {
  struct wlr_addon* addon = wlr_addon_find(&node->addons, &scene_animation_impl, &scene_animation_impl);
  if (addon == NULL) {
    return NULL;
  }
  struct scene_animation* animation = wl_container_of(addon, animation, addon);
  return animation;
}

struct scene_animation* scene_backdrop_animation(const struct scene_effects* effects, struct wlr_scene_node* node) {
  if (effects == NULL || effects->backdrop == 0) {
    return NULL;
  }
  struct scene_animation* animation = scene_animation_get(node);
  return animation != NULL
          && animation->shaders[FX_SLOT_WINDOW] != NULL
          && animation->shaders[FX_SLOT_WINDOW]->kind == FX_EFFECT_BACKDROP
      ? animation
      : NULL;
}

// The nearest self-or-ancestor carrying any populated slot. Callers guard
// with the scene counts so the walk never runs on an effect-free scene.
struct scene_animation* effect_over_node(struct wlr_scene_node* node) {
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    struct scene_animation* animation = scene_animation_get(node);
    if (animation != NULL) {
      return animation;
    }
  }
  return NULL;
}
bool wlr_scene_node_effect_bounds(struct wlr_scene_node* node, struct wlr_box* box) {
  pixman_region32_t bounds;
  pixman_region32_init(&bounds);
  scene_node_bounds(node, 0, 0, &bounds);
  const bool drawn = pixman_region32_not_empty(&bounds);
  const pixman_box32_t* extents = pixman_region32_extents(&bounds);
  *box = drawn ? (struct wlr_box){extents->x1, extents->y1, extents->x2 - extents->x1, extents->y2 - extents->y1}
               : (struct wlr_box){0};
  pixman_region32_fini(&bounds);
  return drawn;
}

// True when `node`'s root-level ancestor sorts above `layer` among the scene
// root's children. Children list order is bottom to top (raise_to_top appends),
// so meeting the layer before the ancestor means the ancestor is above it.
static bool node_above_layer(struct wlr_scene_node* node, struct wlr_scene_tree* layer) {
  struct wlr_scene* scene = scene_node_get_root(node);
  struct wlr_scene_node* top = node;
  while (top->parent != NULL && top->parent != &scene->tree) {
    top = &top->parent->node;
  }
  struct wlr_scene_node* child;
  wl_list_for_each(child, &scene->tree.children, link) {
    if (child == top) {
      return false;
    }
    if (child == &layer->node) {
      return true;
    }
  }
  return false;
}

static bool transient_ancestor(struct wlr_scene_node* node) {
  for (struct wlr_scene_tree* parent = node->parent; parent != NULL; parent = parent->node.parent) {
    struct scene_animation* animation = scene_animation_get(&parent->node);
    if (animation != NULL && (animation->transient || animation->bounded)) {
      return true;
    }
  }
  return false;
}

// Creates, positions, or removes the light proxy for a border slot. Called
// whenever the slot, the layer, or the node's placement changes. Under a
// transient ancestor the proxy and its cache stay, disabled.
static void scene_light_sync(struct scene_effects* effects, struct scene_animation* animation) {
  struct fx_effect_shader* shader = animation->shaders[FX_SLOT_BORDER_EFFECT];
  const struct fx_animation_parameters* parameters = &animation->parameters[FX_SLOT_BORDER_EFFECT];
  int lx, ly;
  const bool wanted = effects != NULL
      && effects->light_layer != NULL
      && shader != NULL
      && shader->renderer != NULL
      && parameters->light.enabled
      && parameters->light.intensity > 0
      && parameters->light.spread > 0
      && wlr_scene_node_coords(animation->node, &lx, &ly)
      && !node_above_layer(animation->node, effects->light_layer);
  if (wanted && transient_ancestor(animation->node)) {
    if (animation->light != NULL) {
      wlr_scene_node_set_enabled(&animation->light->rect->node, false);
    }
    return;
  }
  pixman_region32_t bounds;
  pixman_region32_init(&bounds);
  if (wanted) {
    scene_node_bounds(animation->node, lx, ly, &bounds);
  }
  if (pixman_region32_empty(&bounds)) {
    pixman_region32_fini(&bounds);
    scene_light_remove(animation);
    return;
  }
  struct scene_light* light = animation->light;
  if (light == NULL) {
    light = calloc(1, sizeof(*light));
    if (light == NULL) {
      pixman_region32_fini(&bounds);
      return;
    }
    // The rect only tracks visibility and damage; the addon renders in its place.
    const float color[4] = {0, 0, 0, 0.5f};
    light->rect = wlr_scene_rect_create(effects->light_layer, 1, 1, color);
    if (light->rect == NULL) {
      free(light);
      pixman_region32_fini(&bounds);
      return;
    }
    light->rect->accepts_input = false;
    light->source = animation;
    wlr_addon_init(&light->addon, &light->rect->node.addons, &scene_light_impl, &scene_light_impl);
    animation->light = light;
  }
  if (light->cache == NULL || light->cache->renderer != shader->renderer) {
    fx_effect_light_cache_destroy(light->cache);
    light->cache = fx_effect_light_cache_create(shader->renderer);
  }
  const pixman_box32_t* extents = pixman_region32_extents(&bounds);
  const int margin = (int)ceilf(parameters->light.spread * 2 + 8) + animation_expand(animation);
  int layer_x, layer_y;
  wlr_scene_node_coords(&effects->light_layer->node, &layer_x, &layer_y);
  wlr_scene_node_set_position(&light->rect->node, extents->x1 - margin - layer_x, extents->y1 - margin - layer_y);
  wlr_scene_rect_set_size(light->rect, extents->x2 - extents->x1 + 2 * margin, extents->y2 - extents->y1 + 2 * margin);
  wlr_scene_node_set_enabled(&light->rect->node, true);
  pixman_region32_fini(&bounds);
}

// Re-places the lights of border slots on, above, or inside `node`, and every
// light when `node` is the light layer.
void scene_lights_sync(struct scene_effects* effects, struct wlr_scene_node* node) {
  if (effects == NULL || effects->persistent == 0) {
    return;
  }
  const bool layer = effects->light_layer != NULL && node == &effects->light_layer->node;
  struct scene_animation* animation;
  wl_list_for_each(animation, &effects->animations, link) {
    if ((animation->light != NULL || animation->parameters[FX_SLOT_BORDER_EFFECT].light.enabled)
        && (layer || node_belongs_to(animation->node, node) || node_belongs_to(node, animation->node))) {
      scene_light_sync(effects, animation);
    }
  }
}

static void scene_effects_light_layer_destroy(struct wl_listener* listener, void* data) {
  struct scene_effects* effects = wl_container_of(listener, effects, light_layer_destroy);
  wl_list_remove(&effects->light_layer_destroy.link);
  effects->light_layer = NULL;
  struct scene_animation* animation;
  wl_list_for_each(animation, &effects->animations, link) { scene_light_remove(animation); }
  if (wl_list_empty(&effects->animations)) {
    scene_effects_destroy(&effects->addon);
  }
}

void wlr_scene_set_effect_light_layer(struct wlr_scene* scene, struct wlr_scene_tree* layer) {
  struct scene_effects* effects = scene_effects_get(scene, layer != NULL);
  if (effects == NULL || effects->light_layer == layer) {
    return;
  }
  struct scene_animation* animation;
  if (effects->light_layer != NULL) {
    wl_list_remove(&effects->light_layer_destroy.link);
    wl_list_for_each(animation, &effects->animations, link) { scene_light_remove(animation); }
  }
  effects->light_layer = layer;
  if (layer == NULL) {
    if (wl_list_empty(&effects->animations)) {
      scene_effects_destroy(&effects->addon);
    }
    return;
  }
  effects->light_layer_destroy.notify = scene_effects_light_layer_destroy;
  wl_signal_add(&layer->node.events.destroy, &effects->light_layer_destroy);
  wl_list_for_each(animation, &effects->animations, link) { scene_light_sync(effects, animation); }
}
// The largest expand among the enabled descendants of `node`.
int scene_subtree_effect_expand(struct wlr_scene_node* node) {
  if (node->type != WLR_SCENE_NODE_TREE) {
    return 0;
  }
  int expand = 0;
  struct wlr_scene_node* child;
  wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
    if (!child->enabled) {
      continue;
    }
    struct scene_animation* animation = scene_animation_get(child);
    const int own = animation != NULL ? animation_expand(animation) : 0;
    const int nested = scene_subtree_effect_expand(child);
    expand = own > expand ? own : expand;
    expand = nested > expand ? nested : expand;
  }
  return expand;
}

int scene_node_effect_expand(struct wlr_scene_node* node) {
  int expand = 0;
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    struct scene_animation* animation = scene_animation_get(node);
    if (animation != NULL) {
      const int own = animation_expand(animation);
      expand = own > expand ? own : expand;
    }
  }
  return expand;
}

// The largest expand margin any slot in the scene draws past its node's bounds.
int scene_effects_max_expand(struct scene_effects* effects) {
  int expand = 0;
  if (effects == NULL) {
    return expand;
  }
  struct scene_animation* animation;
  wl_list_for_each(animation, &effects->animations, link) {
    const int own = animation_expand(animation);
    expand = own > expand ? own : expand;
  }
  return expand;
}

// The node's own, its ancestors', and its descendants' expand margins: everything drawn past its bounds.
int scene_node_drawn_expand(struct wlr_scene_node* node) {
  TRACY_ZONE_START_N("scene_node_drawn_expand");
  const int own = scene_node_effect_expand(node);
  const int nested = scene_subtree_effect_expand(node);
  TRACY_ZONE_END;
  return own > nested ? own : nested;
}

int wlr_scene_node_animation_expand(struct wlr_scene_node* node) {
  struct scene_animation* animation = scene_animation_get(node);
  return animation != NULL ? animation_expand(animation) : 0;
}
struct wlr_box animation_effect_interior(const struct scene_animation* animation) {
  const struct wlr_box none = {0};
  const struct fx_effect_shader* shader = animation->shaders[FX_SLOT_BORDER_EFFECT];
  if (shader == NULL
      || shader->kind != FX_EFFECT_BORDER
      || shader->pass_count > 0
      || fx_effect_shader_uses_history(shader)
      || shader->uses_blur
      || animation->light != NULL
      || animation->isolation_group != NULL) {
    return none;
  }
  for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
    if (slot != FX_SLOT_BORDER_EFFECT && animation->shaders[slot] != NULL) {
      return none;
    }
  }
  struct wlr_scene_node* node = animation->node;
  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_node* only = NULL;
    struct wlr_scene_node* child;
    wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
      if (child->enabled) {
        if (only != NULL || scene_animation_get(child) != NULL) {
          return none;
        }
        only = child;
      }
    }
    node = only;
  }
  int x, y;
  if (node == NULL || node->type != WLR_SCENE_NODE_BORDER || !wlr_scene_node_coords(node, &x, &y)) {
    return none;
  }
  return scene_border_interior(wlr_scene_border_from_node(node), x, y);
}

// Damages the node's drawn bounds, including any expand margin, on every
// output. Persistent effects change only what they draw. `min_expand` keeps
// a margin the node's slots drew before they changed. `skip_interior` leaves
// out what a border effect never draws, for a change of its parameters alone.
static void scene_effect_damage(struct wlr_scene_node* node, int min_expand, bool skip_interior) {
  int x, y;
  if (!wlr_scene_node_coords(node, &x, &y)) {
    return;
  }
  pixman_region32_t bounds;
  pixman_region32_init(&bounds);
  scene_node_bounds(node, x, y, &bounds);
  const int expand = scene_node_effect_expand(node);
  const int margin = expand > min_expand ? expand : min_expand;
  if (margin > 0) {
    wlr_region_expand(&bounds, &bounds, margin);
  }
  struct scene_animation* animation = scene_animation_get(node);
  int rx, ry;
  if (animation != NULL && animation->light != NULL && wlr_scene_node_coords(&animation->light->rect->node, &rx, &ry)) {
    const struct wlr_scene_rect* rect = animation->light->rect;
    pixman_region32_union_rect(&bounds, &bounds, rx, ry, rect->width, rect->height);
  }
  if (!pixman_region32_empty(&bounds)) {
    scene_node_note_update(node);
  }
  if (animation != NULL && skip_interior) {
    const struct wlr_box interior = animation_effect_interior(animation);
    pixman_region32_t skipped;
    pixman_region32_init_rect(&skipped, interior.x, interior.y, interior.width, interior.height);
    pixman_region32_subtract(&bounds, &bounds, &skipped);
    pixman_region32_fini(&skipped);
  }
  scene_damage_outputs(scene_node_get_root(node), &bounds);
  pixman_region32_fini(&bounds);
}

bool scene_border_effect_recolor(struct wlr_scene_border* border) {
  struct scene_animation* animation = effect_over_node(&border->node);
  if (animation == NULL) {
    return false;
  }
  const struct wlr_box interior = animation_effect_interior(animation);
  struct wlr_scene_tree* parent = animation->node->parent;
  if (wlr_box_empty(&interior) || (parent != NULL && effect_over_node(&parent->node) != NULL)) {
    return false;
  }
  scene_effect_damage(animation->node, 0, true);
  return true;
}

static void scene_effect_damage_subtree(struct wlr_scene_node* node) {
  struct scene_animation* animation = scene_animation_get(node);
  if (animation != NULL) {
    scene_effect_damage(node, animation_expand(animation), false);
  }
  if (node->type != WLR_SCENE_NODE_TREE) {
    return;
  }
  struct wlr_scene_node* child;
  wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
    if (child->enabled) {
      scene_effect_damage_subtree(child);
    }
  }
}

// Damages the drawn bounds and expand margins of every effect on `node` and
// its enabled descendants. A node that is not drawn has nothing to damage.
void scene_effect_damage_margins(struct wlr_scene_node* node) {
  int x, y;
  // The root goes down with its outputs; nothing is left to damage.
  if (node->parent == NULL
      || scene_effects_get(scene_node_get_root(node), false) == NULL
      || !wlr_scene_node_coords(node, &x, &y)) {
    return;
  }
  scene_effect_damage_subtree(node);
}

static bool uniforms_equal(const struct fx_animation_parameters* a, const struct fx_animation_parameters* b) {
  if (a->uniform_count != b->uniform_count) {
    return false;
  }
  for (unsigned i = 0; i < a->uniform_count && i < FX_UNIFORMS_MAX; i++) {
    const struct fx_uniform* x = &a->uniforms[i];
    const struct fx_uniform* y = &b->uniforms[i];
    if (x->type != y->type || x->count != y->count || strncmp(x->name, y->name, FX_UNIFORM_NAME_MAX) != 0) {
      return false;
    }
    unsigned values = x->count * fx_uniform_components(x->type);
    if (x->type == FX_UNIFORM_INT || x->type == FX_UNIFORM_BOOL) {
      values = values > 4 ? 4 : values;
      if (memcmp(x->ints, y->ints, values * sizeof(x->ints[0])) != 0) {
        return false;
      }
    } else {
      values = values > FX_UNIFORM_FLOATS_MAX ? FX_UNIFORM_FLOATS_MAX : values;
      if (memcmp(x->floats, y->floats, values * sizeof(x->floats[0])) != 0) {
        return false;
      }
    }
  }
  return true;
}

bool parameters_equal(const struct fx_animation_parameters* a, const struct fx_animation_parameters* b) {
  return a->progress == b->progress
      && a->linear_progress == b->linear_progress
      && a->direction == b->direction
      && a->transition_id == b->transition_id
      && memcmp(a->random_seed, b->random_seed, sizeof(a->random_seed)) == 0
      && a->expand == b->expand
      && a->scale == b->scale
      && a->light.enabled == b->light.enabled
      && a->light.spread == b->light.spread
      && a->light.intensity == b->light.intensity
      && a->light.threshold == b->light.threshold
      && a->freeze_history == b->freeze_history
      && uniforms_equal(a, b);
}

bool wlr_scene_node_set_animation_isolation(struct wlr_scene_node* node, unsigned slot, const void* group) {
  assert(slot < FX_ANIMATION_SLOTS);
  struct scene_animation* animation = scene_animation_get(node);
  if (animation == NULL || animation->shaders[slot] == NULL) {
    return false;
  }
  if (animation->isolation_group != group || animation->isolation_slot != slot) {
    animation->isolation_group = group;
    animation->isolation_slot = slot;
    scene_node_note_update(node);
    scene_node_update(&animation->scene->tree.node, NULL);
  }
  return true;
}

// A changed program can switch a shadow between cast and regular, which differ over the whole shadow.
static void scene_damage_shadows_of(struct wlr_scene_node* node) {
  struct wlr_scene* scene = scene_node_get_root(node);
  struct animation_shadow* shadow;
  wl_list_for_each(shadow, &scene->cast_shadows, link) {
    if (shadow->source != NULL && node_within(node, shadow->source)) {
      scene_damage_outputs(scene, &shadow->shadow->node.visible);
    }
  }
}

void wlr_scene_node_set_animation(
    struct wlr_scene_node* node, unsigned slot, struct fx_effect_shader* shader,
    const struct fx_animation_parameters* parameters
) {
  assert(slot < FX_ANIMATION_SLOTS);
  struct scene_animation* animation = scene_animation_get(node);
  if (animation == NULL && shader == NULL) {
    return;
  }
  struct wlr_scene* scene = scene_node_get_root(node);
  if (animation == NULL) {
    animation = calloc(1, sizeof(*animation));
    if (animation == NULL) {
      return;
    }
    animation->node = node;
    animation->scene = scene_node_get_root(node);
    for (unsigned i = 0; i < FX_ANIMATION_SLOTS; i++) {
      fx_animation_history_init(&animation->histories[i]);
    }
    struct scene_effects* effects = scene_effects_get(animation->scene, true);
    if (effects == NULL) {
      free(animation);
      return;
    }
    animation->content_serial = ++effects->content_clock;
    wlr_addon_init(&animation->addon, &node->addons, &scene_animation_impl, &scene_animation_impl);
    wl_list_insert(&effects->animations, &animation->link);
  }
  if (shader == NULL && animation->isolation_slot == slot) {
    animation->isolation_group = NULL;
  }
  struct fx_effect_shader* previous = animation->shaders[slot];
  const bool same_transition = previous != NULL
      && shader != NULL
      && parameters != NULL
      && !fx_slot_persistent(slot)
      && parameters->transition_id == animation->parameters[slot].transition_id;
  // A transient slot restarts when its transition changes; a persistent slot only when its program does
  // (a reload with a new source). Either resets the slot's feedback history.
  const bool restarted =
      previous != NULL && shader != NULL && (fx_slot_persistent(slot) ? previous != shader : !same_transition);
  if (previous != NULL
      && shader != NULL
      && parameters != NULL
      && same_transition
      && previous->renderer == shader->renderer) {
    shader = previous;
  }
  struct fx_animation_parameters next = parameters != NULL ? *parameters : animation->parameters[slot];
  const bool parameters_equal_now = parameters_equal(&next, &animation->parameters[slot]);
  if (previous == shader && !restarted && parameters_equal_now) {
    return;
  }
  // An empty slot changes nothing drawn; keep its parameters for a later bind's restart test.
  if (previous == NULL && shader == NULL) {
    animation->parameters[slot] = next;
    return;
  }
  // Transient slots update the scene root below. Preserve the changed subtree
  // identity for callers tracking only a background layer.
  scene_node_note_update(node);
  if (previous != shader) {
    scene_damage_shadows_of(node);
  }
  if (previous != shader || restarted) {
    fx_animation_history_reset(&animation->histories[slot]);
    if (slot == FX_SLOT_WINDOWS_OUT) {
      animation->close_content = (struct close_capture_size){0};
      animation->close_shadow = (struct close_capture_size){0};
    }
  }
  const int previous_expand = animation_expand(animation);
  animation->shaders[slot] = fx_effect_shader_ref(shader);
  fx_effect_shader_unref(previous);
  if (parameters != NULL || shader != NULL) {
    animation->parameters[slot] = next;
  }
  bool populated = false;
  for (unsigned i = 0; i < FX_ANIMATION_SLOTS; i++) {
    populated |= animation->shaders[i] != NULL;
  }
  const bool was_transient = animation->transient;
  const bool was_persistent = animation->persistent;
  const bool was_bounded = animation->bounded;
  scene_animation_classify(animation);
  const bool presence_changed = previous == NULL
      || shader == NULL
      || was_transient != animation->transient
      || was_persistent != animation->persistent
      || was_bounded != animation->bounded;
  const bool transient_now = animation->transient;
  struct scene_effects* effects = scene_effects_get(animation->scene, false);
  if (effects != NULL) {
    scene_effects_recount(effects);
  }
  if (populated && (animation->shaders[FX_SLOT_BORDER_EFFECT] != NULL || animation->light != NULL)) {
    scene_light_sync(effects, animation);
  }
  if (!populated) {
    scene_effect_damage(node, previous_expand, false);
    scene_animation_destroy(&animation->addon);
    if (!was_transient) {
      scene_node_update(node, NULL);
    } else {
      scene_node_update(&scene->tree.node, NULL);
    }
    return;
  }
  if (transient_now || was_transient) {
    // Progress can change arbitrary texels, so damage the complete scene while custom effects run.
    // Bounded slots fall through: their program only reads and writes texels inside the node.
    scene_node_update(&scene->tree.node, NULL);
  } else if (presence_changed) {
    scene_effect_damage(node, previous_expand, false);
    scene_node_update(node, NULL);
  } else {
    scene_effect_damage(node, previous_expand, previous == shader);
  }
}

void wlr_scene_node_clear_animations(struct wlr_scene_node* node) {
  struct scene_animation* animation = scene_animation_get(node);
  if (animation != NULL) {
    scene_node_note_update(node);
    const bool transient = animation->transient;
    if (!transient) {
      scene_effect_damage(node, 0, false);
      scene_damage_shadows_of(node);
    }
    scene_animation_destroy(&animation->addon);
    if (transient) {
      scene_node_update(&scene_node_get_root(node)->tree.node, NULL);
    } else {
      scene_node_update(node, NULL);
    }
  }
}

bool wlr_scene_node_set_animation_output_clip(struct wlr_scene_node* node, const struct wlr_box* box) {
  struct scene_animation* animation = scene_animation_get(node);
  if (animation == NULL) {
    return false;
  }
  const bool clear = box == NULL;
  if ((clear && !animation->output_clip_enabled)
      || (!clear && animation->output_clip_enabled && wlr_box_equal(&animation->output_clip, box))) {
    return true;
  }
  scene_node_note_update(node);
  struct wlr_scene* scene = scene_node_get_root(node);
  if (clear) {
    animation->output_clip_enabled = false;
    animation->output_clip = (struct wlr_box){0};
  } else {
    animation->output_clip_enabled = true;
    animation->output_clip = *box;
  }
  // Animation effects can sample or produce any texel inside their canvas.
  // Rebuild complete coverage for both the old and new output clip.
  scene_node_update(&scene->tree.node, NULL);
  return true;
}

void wlr_scene_node_copy_animations_for_snapshot(struct wlr_scene_node* destination, struct wlr_scene_node* source) {
  struct scene_animation* animation = scene_animation_get(source);
  if (animation == NULL) {
    return;
  }
  for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
    if (animation->shaders[slot] != NULL) {
      // Outer lifecycle slots (closing and above) become the opening slot; every other slot keeps its index.
      const unsigned destination_slot = slot >= FX_SLOT_WINDOWS_OUT ? FX_SLOT_WINDOWS_IN : slot;
      struct fx_animation_parameters frozen = animation->parameters[slot];
      frozen.light.enabled = false;
      wlr_scene_node_set_animation(destination, destination_slot, animation->shaders[slot], &frozen);
      struct scene_animation* copy = scene_animation_get(destination);
      if (copy != NULL) {
        copy->parameters[destination_slot] = frozen;
        fx_animation_history_move(&copy->histories[destination_slot], &animation->histories[slot]);
      }
    }
  }
}

struct fx_effect_requirements wlr_scene_node_effect_requirements(struct wlr_scene_node* node) {
  struct fx_effect_requirements requirements = {0};
  struct scene_animation* animation = scene_animation_get(node);
  if (animation != NULL) {
    requirements.persistent = animation->persistent;
    requirements.in_place = animation->in_place;
    requirements.light =
        animation->shaders[FX_SLOT_BORDER_EFFECT] != NULL && animation->parameters[FX_SLOT_BORDER_EFFECT].light.enabled;
  }
  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_node* child;
    wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
      const struct fx_effect_requirements nested = wlr_scene_node_effect_requirements(child);
      requirements.persistent |= nested.persistent;
      requirements.in_place |= nested.in_place;
      requirements.light |= nested.light;
    }
  }
  return requirements;
}
