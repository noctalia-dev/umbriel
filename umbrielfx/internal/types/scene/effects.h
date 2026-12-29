#ifndef TYPES_SCENE_EFFECTS_H
#define TYPES_SCENE_EFFECTS_H

#include "render/fx_renderer/animation_history.h"
#include "umbrielfx/render/effect.h"
#include "umbrielfx/types/wlr_scene.h"

struct render_list_entry;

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
  // Takes a new value of the scene's content clock with every update of the
  // node, its subtree, or its ancestors, and with every change to its slots;
  // keys persistent results the renderer keeps. No two animations of a scene
  // ever hold the same value, so a result moved to a snapshot copy never
  // matches the copy.
  uint64_t content_serial;
};

struct scene_effects {
  struct wlr_addon addon;
  struct wlr_scene* scene;
  struct wl_list animations; // scene_animation.link
  unsigned transient;
  unsigned persistent;
  unsigned backdrop;
  unsigned bounded;
  uint64_t content_clock; // last scene_animation.content_serial handed out
  struct wlr_scene_tree* light_layer;
  struct wl_listener light_layer_destroy;
};

struct animation_shadow {
  struct wlr_addon addon;
  struct wl_listener source_destroy;
  struct wlr_scene_shadow* shadow;
  struct wlr_scene_node* source;
  float color[4];
  struct wl_list link; // wlr_scene.cast_shadows
  // Takes a new value of the scene's cast shadow clock with every update of the
  // source, its subtree, or its ancestors.
  uint64_t source_serial;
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

// Gives every persistent animation whose node is `changed`, below it, or
// above it a new content serial, and every shadow with such a source a new
// source serial.
void scene_effects_note_update(struct wlr_scene_node* changed);

// Drops the border-effect results kept for `output`.
void scene_effects_drop_results(struct scene_effects* effects, struct wlr_output* output);

// Drops the results kept for `output` by effects that draw none of `entries`, its render list: a hidden or covered
// window holds no buffers. Pinned by effects-kept-border-effect.
void scene_effects_drop_unlisted_results(
    struct scene_effects* effects, struct wlr_output* output, const struct render_list_entry* entries, int count
);

int animation_expand_excluding(const struct scene_animation* animation, unsigned excluded_slot);

int animation_expand(const struct scene_animation* animation);

// Whole layout pixels inside the border's hole that nothing the border draws
// reaches, for a border at (x, y). Empty when none are safe.
struct wlr_box scene_border_interior(struct wlr_scene_border* border, int x, int y);

// The part of an animation's drawn box, in layout coordinates, that its border
// effect always leaves transparent: the program's result is cut out of the
// client hole. Empty when another slot, the light, or more than the border
// itself draws there, or when the program needs its whole box every frame.
struct wlr_box animation_effect_interior(const struct scene_animation* animation);

// Damages a recolored border through its own border effect, without the client
// hole. False when more than that effect covers the border, or when no part of
// the hole is safe to leave out; the caller then updates the whole node.
bool scene_border_effect_recolor(struct wlr_scene_border* border);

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
