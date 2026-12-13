#ifndef TYPES_SCENE_EFFECTS_H
#define TYPES_SCENE_EFFECTS_H

#include "render/fx_renderer/animation_history.h"
#include "umbrielfx/render/effect.h"
#include "umbrielfx/types/wlr_scene.h"

struct close_capture_size {
  double width, height;
};

// Addons preserve the wlroots node/tree ABI. Each scene keeps its own list so
// one scene's effects never change another scene's policy (a view's capture
// scene must not inherit the desktop's animation state).
struct scene_animation {
  struct wlr_addon addon;
  struct wl_list link; // scene_effects.animations
  struct wlr_scene_node* node;
  struct wlr_scene* scene;
  struct fx_effect_shader* shaders[FX_ANIMATION_SLOTS];
  struct fx_animation_parameters parameters[FX_ANIMATION_SLOTS];
  struct fx_animation_history histories[FX_ANIMATION_SLOTS];
  struct close_capture_size close_content, close_shadow;
  // Opaque identity shared by roots whose native backdrop belongs together.
  const void* isolation_group;
  unsigned isolation_slot;
  bool output_clip_enabled;
  struct wlr_box output_clip;
  // Populated-slot classes. Transient slots keep the scene-wide conservative
  // policy; persistent slots only ever affect their own subtree and outputs.
  // Bounded slots are transient slots whose programs are all shape-preserving
  // and pointwise: their result stays inside the node's bounds, so they only
  // damage, uncull, and veto scanout for their own subtree and outputs.
  bool transient;
  bool persistent;
  bool bounded;
  bool in_place;
  bool full_damage_box;
  struct scene_light* light;
};

struct scene_effects {
  struct wlr_addon addon;
  struct wlr_scene* scene;
  struct wl_list animations; // scene_animation.link
  unsigned transient;
  unsigned persistent;
  unsigned backdrop;
  unsigned bounded;
  struct wlr_scene_tree* light_layer;
  struct wl_listener light_layer_destroy;
};

struct animation_shadow {
  struct wlr_addon addon;
  struct wl_listener source_destroy;
  struct wlr_scene_shadow* shadow;
  struct wlr_scene_node* source;
  float color[4];
};

// A border slot's light: an input-transparent rect in the scene's light layer
// that marks where the light draws and what it damages.
struct scene_light {
  struct wlr_addon addon;
  struct wlr_scene_rect* rect;
  struct scene_animation* source;
  struct fx_effect_light_cache* cache;
  struct fx_effect_light_cache* capture_cache;
};

struct scene_effects* scene_effects_get(struct wlr_scene* scene, bool create);

int animation_expand_excluding(const struct scene_animation* animation, unsigned excluded_slot);

int animation_expand(const struct scene_animation* animation);

struct animation_shadow* animation_shadow_get(struct wlr_scene_node* node);

struct scene_light* scene_light_from_node(struct wlr_scene_node* node);

struct scene_animation* scene_animation_get(struct wlr_scene_node* node);

// The node's own animation when its window slot holds a backdrop program; NULL on a scene without backdrops.
struct scene_animation* scene_backdrop_animation(const struct scene_effects* effects, struct wlr_scene_node* node);

struct scene_animation* effect_over_node(struct wlr_scene_node* node);

void scene_lights_sync(struct scene_effects* effects, struct wlr_scene_node* node);

int scene_subtree_effect_expand(struct wlr_scene_node* node);

int scene_node_effect_expand(struct wlr_scene_node* node);

int scene_effects_max_expand(struct scene_effects* effects);

int scene_node_drawn_expand(struct wlr_scene_node* node);

void scene_effect_damage_margins(struct wlr_scene_node* node);

bool parameters_equal(const struct fx_animation_parameters* a, const struct fx_animation_parameters* b);

#endif
