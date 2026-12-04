#include "umbrielfx/types/wlr_scene.h"

#include "render/color.h"
#include "render/fx_renderer/animation_history.h"
#include "render/fx_renderer/effect.h"
#include "render/fx_renderer/fx_renderer.h"
#include "render/tracy.h"
#include "types/fx/clipped_region.h"
#include "types/wlr_output.h"
#include "types/wlr_scene.h"
#include "umbrielfx/render/fx_renderer/fx_offscreen_buffers.h"
#include "umbrielfx/render/fx_renderer/fx_renderer.h"
#include "umbrielfx/render/pass.h"
#include "umbrielfx/types/fx/blur_data.h"
#include "umbrielfx/types/fx/clipped_region.h"
#include "umbrielfx/types/scene_capture.h"
#include "util/array.h"
#include "util/env.h"
#include "util/matrix.h"
#include "util/time.h"

#include <assert.h>
#include <math.h>
#include <pixman.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>
#include <wlr/backend.h>
#include <wlr/config.h>
#include <wlr/render/drm_syncobj.h>
#include <wlr/render/swapchain.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_color_management_v1.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_damage_ring.h>
#include <wlr/types/wlr_gamma_control_v1.h>
#include <wlr/types/wlr_linux_dmabuf_v1.h>
#include <wlr/types/wlr_presentation_time.h>
#include <wlr/util/log.h>
#include <wlr/util/region.h>
#include <wlr/util/transform.h>

#if WLR_HAS_XWAYLAND
#include <wlr/xwayland/xwayland.h>
#endif

#define DMABUF_FEEDBACK_DEBOUNCE_FRAMES 30
#define HIGHLIGHT_DAMAGE_FADEOUT_TIME 250

static void capture_policy_reparent(struct wlr_scene_node* node, struct wlr_scene* from, struct wlr_scene* to);

struct wlr_scene_tree* wlr_scene_tree_from_node(struct wlr_scene_node* node) {
  assert(node->type == WLR_SCENE_NODE_TREE);
  struct wlr_scene_tree* tree = wl_container_of(node, tree, node);
  return tree;
}

struct wlr_scene_rect* wlr_scene_rect_from_node(struct wlr_scene_node* node) {
  assert(node->type == WLR_SCENE_NODE_RECT);
  struct wlr_scene_rect* rect = wl_container_of(node, rect, node);
  return rect;
}

struct wlr_scene_border* wlr_scene_border_from_node(struct wlr_scene_node* node) {
  assert(node->type == WLR_SCENE_NODE_BORDER);
  struct wlr_scene_border* border = wl_container_of(node, border, node);
  return border;
}

struct wlr_scene_optimized_blur* wlr_scene_optimized_blur_from_node(struct wlr_scene_node* node) {
  assert(node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR);
  struct wlr_scene_optimized_blur* blur_node = wl_container_of(node, blur_node, node);
  return blur_node;
}

struct wlr_scene_buffer* wlr_scene_buffer_from_node(struct wlr_scene_node* node) {
  assert(node->type == WLR_SCENE_NODE_BUFFER);
  struct wlr_scene_buffer* buffer = wl_container_of(node, buffer, node);
  return buffer;
}

struct wlr_scene_shadow* wlr_scene_shadow_from_node(struct wlr_scene_node* node) {
  assert(node->type == WLR_SCENE_NODE_SHADOW);
  struct wlr_scene_shadow* shadow = wl_container_of(node, shadow, node);
  return shadow;
}

struct wlr_scene_blur* wlr_scene_blur_from_node(struct wlr_scene_node* node) {
  assert(node->type == WLR_SCENE_NODE_BLUR);
  struct wlr_scene_blur* blur = wl_container_of(node, blur, node);
  return blur;
}

struct wlr_scene* scene_node_get_root(struct wlr_scene_node* node) {
  struct wlr_scene_tree* tree;
  if (node->type == WLR_SCENE_NODE_TREE) {
    tree = wlr_scene_tree_from_node(node);
  } else {
    tree = node->parent;
  }

  while (tree->node.parent != NULL) {
    tree = tree->node.parent;
  }
  struct wlr_scene* scene = wl_container_of(tree, scene, tree);
  return scene;
}

static void scene_node_init(struct wlr_scene_node* node, enum wlr_scene_node_type type, struct wlr_scene_tree* parent) {
  *node = (struct wlr_scene_node){
      .type = type,
      .parent = parent,
      .enabled = true,
  };

  wl_list_init(&node->link);

  wl_signal_init(&node->events.destroy);
  pixman_region32_init(&node->visible);

  if (parent != NULL) {
    wl_list_insert(parent->children.prev, &node->link);
  }

  wlr_addon_set_init(&node->addons);
}

// Observe subtree changes without extending the node/tree structs shared with
// wlroots. Only roots with listeners allocate this addon.
struct scene_node_update_observer {
  struct wlr_addon addon;
  struct wl_signal update;
};

static void scene_node_update_observer_destroy(struct wlr_addon* addon) {
  struct scene_node_update_observer* observer = wl_container_of(addon, observer, addon);
  assert(wl_list_empty(&observer->update.listener_list));
  wlr_addon_finish(addon);
  free(observer);
}

static const struct wlr_addon_interface scene_node_update_observer_impl = {
    .name = "scene_node_update_observer",
    .destroy = scene_node_update_observer_destroy,
};

static struct scene_node_update_observer* scene_node_update_observer_get(struct wlr_scene_node* node) {
  struct wlr_addon* addon =
      wlr_addon_find(&node->addons, &scene_node_update_observer_impl, &scene_node_update_observer_impl);
  if (addon == NULL) {
    return NULL;
  }
  struct scene_node_update_observer* observer = wl_container_of(addon, observer, addon);
  return observer;
}

bool wlr_scene_node_add_update_listener(struct wlr_scene_node* node, struct wl_listener* listener) {
  struct scene_node_update_observer* observer = scene_node_update_observer_get(node);
  if (observer == NULL) {
    observer = calloc(1, sizeof(*observer));
    if (observer == NULL) {
      return false;
    }
    wl_signal_init(&observer->update);
    wlr_addon_init(&observer->addon, &node->addons, &scene_node_update_observer_impl, &scene_node_update_observer_impl);
  }
  wl_signal_add(&observer->update, listener);
  return true;
}

static void scene_output_damage_whole(struct wlr_scene_output* scene_output);

static void scene_node_note_update(struct wlr_scene_node* node) {
  struct wlr_scene_output* output;
  wl_list_for_each(output, &scene_node_get_root(node)->outputs, link) {
    if (output->capture_exclusion_active) {
      scene_output_damage_whole(output);
    }
  }
  struct wlr_scene_node* changed = node;
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    struct scene_node_update_observer* observer = scene_node_update_observer_get(node);
    if (observer != NULL) {
      wl_signal_emit_mutable(&observer->update, changed);
    }
  }
}

struct highlight_region {
  pixman_region32_t region;
  struct timespec when;
  struct wl_list link;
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
  unsigned bounded;
  struct wlr_scene_tree* light_layer;
  struct wl_listener light_layer_destroy;
};

static void output_effects_release_capture(struct wlr_scene_output* scene_output);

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

static struct scene_effects* scene_effects_get(struct wlr_scene* scene, bool create) {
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
  effects->bounded = 0;
  struct scene_animation* animation;
  wl_list_for_each(animation, &effects->animations, link) {
    effects->transient += animation->transient;
    effects->persistent += animation->persistent;
    effects->bounded += animation->bounded;
  }
}

static int animation_expand_excluding(const struct scene_animation* animation, unsigned excluded_slot) {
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

static int animation_expand(const struct scene_animation* animation) {
  return animation_expand_excluding(animation, FX_ANIMATION_SLOTS);
}

struct animation_shadow {
  struct wlr_addon addon;
  struct wl_listener source_destroy;
  struct wlr_scene_shadow* shadow;
  struct wlr_scene_node* source;
  float color[4];
};

static void animation_shadow_destroy(struct wlr_addon* addon) {
  struct animation_shadow* shadow = wl_container_of(addon, shadow, addon);
  if (shadow->source != NULL) {
    wl_list_remove(&shadow->source_destroy.link);
  }
  wlr_addon_finish(addon);
  free(shadow);
}

static const struct wlr_addon_interface animation_shadow_impl = {
    .name = "animation_shadow",
    .destroy = animation_shadow_destroy,
};

static struct animation_shadow* animation_shadow_get(struct wlr_scene_node* node) {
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
}

// A border slot's light: an input-transparent rect in the scene's light layer
// that marks where the light draws and what it damages.
struct scene_light {
  struct wlr_addon addon;
  struct wlr_scene_rect* rect;
  struct scene_animation* source;
  struct fx_effect_light_cache* cache;
  struct fx_effect_light_cache* capture_cache;
};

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

static struct scene_light* scene_light_from_node(struct wlr_scene_node* node) {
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

static struct scene_animation* scene_animation_get(struct wlr_scene_node* node) {
  struct wlr_addon* addon = wlr_addon_find(&node->addons, &scene_animation_impl, &scene_animation_impl);
  if (addon == NULL) {
    return NULL;
  }
  struct scene_animation* animation = wl_container_of(addon, animation, addon);
  return animation;
}

// The nearest self-or-ancestor carrying any populated slot. Callers guard
// with the scene counts so the walk never runs on an effect-free scene.
static struct scene_animation* effect_over_node(struct wlr_scene_node* node) {
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    struct scene_animation* animation = scene_animation_get(node);
    if (animation != NULL) {
      return animation;
    }
  }
  return NULL;
}

static void scene_buffer_set_buffer(struct wlr_scene_buffer* scene_buffer, struct wlr_buffer* buffer);
static void scene_buffer_set_texture(struct wlr_scene_buffer* scene_buffer, struct wlr_texture* texture);
static void scene_effect_damage_margins(struct wlr_scene_node* node);

void wlr_scene_node_destroy(struct wlr_scene_node* node) {
  if (node == NULL) {
    return;
  }

  // We want to call the destroy listeners before we do anything else
  // in case the destroy signal would like to remove children before they
  // are recursively destroyed.
  wl_signal_emit_mutable(&node->events.destroy, NULL);
  // Effect margins are damaged while the slots still exist: finishing the
  // addons drops them before the disable damage below.
  scene_effect_damage_margins(node);
  wlr_addon_set_finish(&node->addons);

  wlr_scene_node_set_enabled(node, false);

  struct wlr_scene* scene = scene_node_get_root(node);
  if (node->type == WLR_SCENE_NODE_BUFFER) {
    struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(node);

    uint64_t active = scene_buffer->active_outputs;
    if (active) {
      struct wlr_scene_output* scene_output;
      wl_list_for_each(scene_output, &scene->outputs, link) {
        if (active & (1ull << scene_output->index)) {
          wl_signal_emit_mutable(&scene_buffer->events.output_leave, scene_output);
        }
      }
    }

    scene_buffer_set_buffer(scene_buffer, NULL);
    scene_buffer_set_texture(scene_buffer, NULL);
    pixman_region32_fini(&scene_buffer->opaque_region);
    wlr_drm_syncobj_timeline_unref(scene_buffer->wait_timeline);
    linked_node_destroy(&scene_buffer->blur);
    if (scene_buffer->decode_transform != NULL) {
      wlr_color_transform_unref(scene_buffer->decode_transform);
      scene_buffer->decode_transform = NULL;
    }

    assert(wl_list_empty(&scene_buffer->events.output_leave.listener_list));
    assert(wl_list_empty(&scene_buffer->events.output_enter.listener_list));
    assert(wl_list_empty(&scene_buffer->events.outputs_update.listener_list));
    assert(wl_list_empty(&scene_buffer->events.output_sample.listener_list));
    assert(wl_list_empty(&scene_buffer->events.frame_done.listener_list));
  } else if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_tree* scene_tree = wlr_scene_tree_from_node(node);

    if (scene_tree == &scene->tree) {
      assert(!node->parent);
      struct wlr_scene_output *scene_output, *scene_output_tmp;
      wl_list_for_each_safe(scene_output, scene_output_tmp, &scene->outputs, link) {
        wlr_scene_output_destroy(scene_output);
      }

      wl_list_remove(&scene->linux_dmabuf_v1_destroy.link);
      wl_list_remove(&scene->gamma_control_manager_v1_destroy.link);
      wl_list_remove(&scene->gamma_control_manager_v1_set_gamma.link);
      wl_list_remove(&scene->color_manager_v1_destroy.link);
    } else {
      assert(node->parent);
    }

    struct wlr_scene_node *child, *child_tmp;
    wl_list_for_each_safe(child, child_tmp, &scene_tree->children, link) { wlr_scene_node_destroy(child); }
  } else if (node->type == WLR_SCENE_NODE_BLUR) {
    struct wlr_scene_blur* blur = wlr_scene_blur_from_node(node);
    linked_node_destroy(&blur->transparency_mask_source);
  }

  assert(wl_list_empty(&node->events.destroy.listener_list));

  wl_list_remove(&node->link);
  pixman_region32_fini(&node->visible);
  free(node);
}

static void scene_tree_init(struct wlr_scene_tree* tree, struct wlr_scene_tree* parent) {
  *tree = (struct wlr_scene_tree){0};
  scene_node_init(&tree->node, WLR_SCENE_NODE_TREE, parent);
  wl_list_init(&tree->children);
}

struct wlr_scene* wlr_scene_create(void) {
  struct wlr_scene* scene = calloc(1, sizeof(*scene));
  if (scene == NULL) {
    return NULL;
  }

  scene_tree_init(&scene->tree, NULL);

  wl_list_init(&scene->outputs);
  wl_list_init(&scene->linux_dmabuf_v1_destroy.link);
  wl_list_init(&scene->gamma_control_manager_v1_destroy.link);
  wl_list_init(&scene->gamma_control_manager_v1_set_gamma.link);
  wl_list_init(&scene->color_manager_v1_destroy.link);

  scene->restack_xwayland_surfaces = true;

  const char* debug_damage_options[] = {"none", "rerender", "highlight", NULL};

  scene->debug_damage_option = env_parse_switch("WLR_SCENE_DEBUG_DAMAGE", debug_damage_options);
  scene->direct_scanout = !env_parse_bool("WLR_SCENE_DISABLE_DIRECT_SCANOUT");
  scene->calculate_visibility = !env_parse_bool("WLR_SCENE_DISABLE_VISIBILITY");
  scene->highlight_transparent_region = env_parse_bool("WLR_SCENE_HIGHLIGHT_TRANSPARENT_REGION");

  scene->blur_data = blur_data_get_default();
  scene->background_color[3] = 1.0f;

  return scene;
}

struct wlr_scene_tree* wlr_scene_tree_create(struct wlr_scene_tree* parent) {
  assert(parent);

  struct wlr_scene_tree* tree = calloc(1, sizeof(*tree));
  if (tree == NULL) {
    return NULL;
  }

  scene_tree_init(tree, parent);
  return tree;
}

// Per-tree clip, kept out of line: struct wlr_scene embeds wlr_scene_tree by
// value, so growing that struct would move every wlr_scene member that follows
// it out from under the scene helpers a compositor links from wlroots proper.
struct scene_tree_clip {
  struct wlr_addon addon;
  struct wlr_box box;
};

static void scene_tree_clip_addon_destroy(struct wlr_addon* addon) {
  struct scene_tree_clip* clip = wl_container_of(addon, clip, addon);
  wlr_addon_finish(&clip->addon);
  free(clip);
}

static const struct wlr_addon_interface scene_tree_clip_addon_impl = {
    .name = "scene_tree_clip",
    .destroy = scene_tree_clip_addon_destroy,
};

// NULL when the tree is unclipped. The impl doubles as the addon owner: there is
// exactly one clip per tree.
static struct scene_tree_clip* scene_tree_clip_try_get(struct wlr_scene_tree* tree) {
  struct wlr_addon* addon =
      wlr_addon_find(&tree->node.addons, &scene_tree_clip_addon_impl, &scene_tree_clip_addon_impl);
  if (addon == NULL) {
    return NULL;
  }

  struct scene_tree_clip* clip = wl_container_of(addon, clip, addon);
  return clip;
}

// An arbitrary clip is independent of a tree's rectangular clip, so callers can
// apply a shape without replacing the output or workspace containment scissor.
struct scene_node_clip {
  struct wlr_addon addon;
  pixman_region32_t region;
};

static void scene_node_clip_addon_destroy(struct wlr_addon* addon) {
  struct scene_node_clip* clip = wl_container_of(addon, clip, addon);
  wlr_addon_finish(&clip->addon);
  pixman_region32_fini(&clip->region);
  free(clip);
}

static const struct wlr_addon_interface scene_node_clip_addon_impl = {
    .name = "scene_node_clip",
    .destroy = scene_node_clip_addon_destroy,
};

static struct scene_node_clip* scene_node_clip_try_get(const struct wlr_scene_node* node) {
  struct wlr_addon* addon =
      wlr_addon_find((struct wlr_addon_set*)&node->addons, &scene_node_clip_addon_impl, &scene_node_clip_addon_impl);
  if (addon == NULL) {
    return NULL;
  }
  struct scene_node_clip* clip = wl_container_of(addon, clip, addon);
  return clip;
}

// Corrections live in addons to preserve the embedded wlroots scene structs' ABI.
struct scene_fractional_transform {
  struct wlr_addon addon;
  double x, y, scale_x, scale_y;
};

static void scene_fractional_transform_destroy(struct wlr_addon* addon) {
  struct scene_fractional_transform* transform = wl_container_of(addon, transform, addon);
  wlr_addon_finish(addon);
  free(transform);
}

static const struct wlr_addon_interface scene_fractional_transform_impl = {
    .name = "scene_fractional_transform",
    .destroy = scene_fractional_transform_destroy,
};

static struct scene_fractional_transform* scene_fractional_transform_get(struct wlr_scene_node* node) {
  struct wlr_addon* addon =
      wlr_addon_find(&node->addons, &scene_fractional_transform_impl, &scene_fractional_transform_impl);
  struct scene_fractional_transform* transform = NULL;
  return addon != NULL ? wl_container_of(addon, transform, addon) : NULL;
}

// Composed map from logical to presented layout coordinates.
struct scene_presentation {
  double x, y, scale_x, scale_y;
  // Ancestor clips still transform when a child's correction cancels their map.
  bool active;
};

static struct scene_presentation scene_presentation_transform(struct wlr_scene_node* node) {
  struct scene_presentation map = {.scale_x = 1, .scale_y = 1};
  int x, y;
  wlr_scene_node_coords(node, &x, &y);
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    const struct scene_fractional_transform* transform = scene_fractional_transform_get(node);
    if (transform != NULL) {
      map.x = x + transform->x + (map.x - x) * transform->scale_x;
      map.y = y + transform->y + (map.y - y) * transform->scale_y;
      map.scale_x *= transform->scale_x;
      map.scale_y *= transform->scale_y;
      map.active = true;
    }
    x -= node->x;
    y -= node->y;
  }
  return map;
}

static struct wlr_fbox presentation_box(const struct wlr_box* box, const struct scene_presentation* map) {
  return (struct wlr_fbox){
      .x = box->x * map->scale_x + map->x,
      .y = box->y * map->scale_y + map->y,
      .width = box->width * map->scale_x,
      .height = box->height * map->scale_y,
  };
}

void wlr_scene_node_get_presentation_box(
    struct wlr_scene_node* node, const struct wlr_box* box, struct wlr_fbox* presented
) {
  const struct scene_presentation map = scene_presentation_transform(node);
  *presented = presentation_box(box, &map);
}

static struct wlr_box presentation_bounds(const struct wlr_fbox* box, bool outward) {
  const int x = outward ? floor(box->x) : ceil(box->x);
  const int y = outward ? floor(box->y) : ceil(box->y);
  const int right = outward ? ceil(box->x + box->width) : floor(box->x + box->width);
  const int bottom = outward ? ceil(box->y + box->height) : floor(box->y + box->height);
  return (struct wlr_box){x, y, right > x ? right - x : 0, bottom > y ? bottom - y : 0};
}

static void scene_presentation_region(struct wlr_scene_node* node, pixman_region32_t* region, bool outward) {
  const struct scene_presentation map = scene_presentation_transform(node);
  if (!map.active) {
    return;
  }
  pixman_region32_t result;
  pixman_region32_init(&result);
  int count;
  const pixman_box32_t* rects = pixman_region32_rectangles(region, &count);
  for (int i = 0; i < count; ++i) {
    const struct wlr_box box = {rects[i].x1, rects[i].y1, rects[i].x2 - rects[i].x1, rects[i].y2 - rects[i].y1};
    const struct wlr_fbox presented = presentation_box(&box, &map);
    const struct wlr_box bounds = presentation_bounds(&presented, outward);
    pixman_region32_union_rect(&result, &result, bounds.x, bounds.y, bounds.width, bounds.height);
  }
  pixman_region32_copy(region, &result);
  pixman_region32_fini(&result);
}

void scene_presentation_bounds(struct wlr_scene_node* node, struct wlr_box* box) {
  const struct scene_presentation map = scene_presentation_transform(node);
  if (!map.active) {
    return;
  }
  const struct wlr_fbox presented = presentation_box(box, &map);
  *box = presentation_bounds(&presented, true);
}

// Copies this node's combined clip in layout coordinates. Unlike an empty
// rectangle passed to the rectangular API, an empty region clips everything.
static bool scene_node_logical_clip(struct wlr_scene_node* node, int lx, int ly, pixman_region32_t* region) {
  struct scene_node_clip* clip = scene_node_clip_try_get(node);
  struct scene_tree_clip* rectangle =
      node->type == WLR_SCENE_NODE_TREE ? scene_tree_clip_try_get(wlr_scene_tree_from_node(node)) : NULL;
  if (clip == NULL && rectangle == NULL) {
    return false;
  }
  if (clip != NULL) {
    pixman_region32_copy(region, &clip->region);
    if (rectangle != NULL) {
      pixman_region32_intersect_rect(
          region, region, rectangle->box.x, rectangle->box.y, rectangle->box.width, rectangle->box.height
      );
    }
  } else {
    pixman_region32_union_rect(
        region, region, rectangle->box.x, rectangle->box.y, rectangle->box.width, rectangle->box.height
    );
  }
  pixman_region32_translate(region, lx, ly);
  return true;
}

static bool scene_node_local_clip(struct wlr_scene_node* node, int lx, int ly, pixman_region32_t* region) {
  const bool clipped = scene_node_logical_clip(node, lx, ly, region);
  if (clipped) {
    scene_presentation_region(node, region, true);
  }
  return clipped;
}

typedef bool (*scene_node_box_iterator_func_t)(
    struct wlr_scene_node* node, int sx, int sy, const pixman_region32_t* acc_clip, void* data
);

// acc_clip intersects every clip above and on node, in layout coordinates.
// NULL means unrestricted, while an empty region means fully clipped. Do not
// narrow the search box: nodes leaving a clip must still have visibility reset.
static bool _scene_nodes_in_box(
    struct wlr_scene_node* node, struct wlr_box* box, scene_node_box_iterator_func_t iterator, void* user_data, int lx,
    int ly, const pixman_region32_t* acc_clip
) {
  if (!node->enabled) {
    return false;
  }

  pixman_region32_t local_clip;
  pixman_region32_init(&local_clip);
  const bool has_clip = scene_node_local_clip(node, lx, ly, &local_clip);
  if (has_clip) {
    if (acc_clip != NULL) {
      pixman_region32_intersect(&local_clip, &local_clip, acc_clip);
    }
    acc_clip = &local_clip;
  }

  bool found = false;
  switch (node->type) {
  case WLR_SCENE_NODE_TREE:;
    struct wlr_scene_tree* scene_tree = wlr_scene_tree_from_node(node);
    struct wlr_scene_node* child;
    wl_list_for_each_reverse(child, &scene_tree->children, link) {
      if (_scene_nodes_in_box(child, box, iterator, user_data, lx + child->x, ly + child->y, acc_clip)) {
        found = true;
        break;
      }
    }
    break;
  case WLR_SCENE_NODE_RECT:
  case WLR_SCENE_NODE_BORDER:
  case WLR_SCENE_NODE_BUFFER:
  case WLR_SCENE_NODE_SHADOW:
  case WLR_SCENE_NODE_OPTIMIZED_BLUR:
  case WLR_SCENE_NODE_BLUR:;
    struct wlr_box node_box = {.x = lx, .y = ly};
    scene_node_get_size(node, &node_box.width, &node_box.height);
    scene_presentation_bounds(node, &node_box);
    found = wlr_box_intersection(&node_box, &node_box, box) && iterator(node, lx, ly, acc_clip, user_data);
    break;
  }

  pixman_region32_fini(&local_clip);
  return found;
}

// Seeds walks started below the scene root with every ancestor's clip.
static bool scene_node_ancestor_clip(struct wlr_scene_node* node, int lx, int ly, pixman_region32_t* acc) {
  struct wlr_scene_tree* parent = node->parent;
  if (parent == NULL) {
    return false;
  }

  int plx = lx - node->x;
  int ply = ly - node->y;
  bool clipped = scene_node_ancestor_clip(&parent->node, plx, ply, acc);
  pixman_region32_t parent_clip;
  pixman_region32_init(&parent_clip);
  if (scene_node_local_clip(&parent->node, plx, ply, &parent_clip)) {
    if (clipped) {
      pixman_region32_intersect(acc, acc, &parent_clip);
    } else {
      pixman_region32_copy(acc, &parent_clip);
    }
    clipped = true;
  }
  pixman_region32_fini(&parent_clip);
  return clipped;
}

static bool scene_nodes_in_box(
    struct wlr_scene_node* node, struct wlr_box* box, scene_node_box_iterator_func_t iterator, void* user_data
) {
  int x, y;
  wlr_scene_node_coords(node, &x, &y);

  pixman_region32_t acc_clip;
  pixman_region32_init(&acc_clip);
  bool clipped = scene_node_ancestor_clip(node, x, y, &acc_clip);
  bool found = _scene_nodes_in_box(node, box, iterator, user_data, x, y, clipped ? &acc_clip : NULL);
  pixman_region32_fini(&acc_clip);
  return found;
}

static pixman_region32_t
create_corner_location_region(struct fx_corner_radii corners, int x, int y, int width, int height) {
  pixman_region32_t corner_region;
  pixman_region32_init(&corner_region);
  if (corners.top_left) {
    pixman_region32_union_rect(&corner_region, &corner_region, x, y, corners.top_left, corners.top_left);
  }

  if (corners.top_right) {
    pixman_region32_union_rect(
        &corner_region, &corner_region, x + (width - corners.top_right), y, corners.top_right, corners.top_right
    );
  }

  if (corners.bottom_left) {
    pixman_region32_union_rect(
        &corner_region, &corner_region, x, y + (height - corners.bottom_left), corners.bottom_left, corners.bottom_left
    );
  }

  if (corners.bottom_right) {
    pixman_region32_union_rect(
        &corner_region, &corner_region, x + (width - corners.bottom_right), y + (height - corners.bottom_right),
        corners.bottom_right, corners.bottom_right
    );
  }

  return corner_region;
}

// `effects` is the scene's effect state, already looked up by the caller (NULL
// when the scene has none). Transient animations keep the conservative
// scene-wide policy. A persistent effect only exempts its own subtree: the
// program may expose pixels its input would have covered.
static void scene_node_logical_opaque_region(
    const struct scene_effects* effects, struct wlr_scene_node* node, int x, int y, pixman_region32_t* opaque
) {
  if (effects != NULL
      && (effects->transient > 0
          || ((effects->persistent > 0 || effects->bounded > 0) && effect_over_node(node) != NULL))) {
    return;
  }
  int width, height;
  scene_node_get_size(node, &width, &height);

  if (node->type == WLR_SCENE_NODE_RECT) {
    struct wlr_scene_rect* scene_rect = wlr_scene_rect_from_node(node);
    if (scene_rect->color[3] != 1) {
      return;
    }

    pixman_region32_fini(opaque);
    pixman_region32_init_rect(opaque, x, y, width, height);

    // subtract corners from opaque region
    if (!fx_corner_radii_is_empty(&scene_rect->corners)) {
      pixman_region32_t corners = create_corner_location_region(scene_rect->corners, x, y, width, height);
      pixman_region32_subtract(opaque, opaque, &corners);
      pixman_region32_fini(&corners);
    }

    // subtract clipped area from opaque region
    if (!wlr_box_empty(&scene_rect->clipped_region.area)) {
      struct wlr_box* clipped = &scene_rect->clipped_region.area;
      pixman_region32_t clipped_region;
      pixman_region32_init_rect(&clipped_region, clipped->x + x, clipped->y + y, clipped->width, clipped->height);
      if (scene_rect->clipped_region.inside) {
        pixman_region32_intersect(opaque, opaque, &clipped_region);
        pixman_region32_t corners = create_corner_location_region(
            scene_rect->clipped_region.corners, clipped->x + x, clipped->y + y, clipped->width, clipped->height
        );
        pixman_region32_subtract(opaque, opaque, &corners);
        pixman_region32_fini(&corners);
      } else {
        pixman_region32_subtract(opaque, opaque, &clipped_region);
      }
      pixman_region32_fini(&clipped_region);
    }
    return;
  } else if (node->type == WLR_SCENE_NODE_BORDER) {
    // Border edges are antialiased and the center is transparent.
    return;
  } else if (node->type == WLR_SCENE_NODE_BUFFER) {
    struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(node);

    if (!scene_buffer->buffer) {
      return;
    }

    if (scene_buffer->opacity != 1) {
      return;
    }

    if (!scene_buffer->buffer_is_opaque) {
      pixman_region32_copy(opaque, &scene_buffer->opaque_region);
      pixman_region32_intersect_rect(opaque, opaque, 0, 0, width, height);
      pixman_region32_translate(opaque, x, y);
    } else {
      pixman_region32_fini(opaque);
      pixman_region32_init_rect(opaque, x, y, width, height);
    }

    // The draw is confined to the corner box and rounded at its corners, so
    // neither the part outside it nor the area under an arc is opaque.
    struct wlr_box arc_box = {x, y, width, height};
    if (!wlr_box_empty(&scene_buffer->corner_box)) {
      arc_box = scene_buffer->corner_box;
      arc_box.x += x;
      arc_box.y += y;
      pixman_region32_intersect_rect(opaque, opaque, arc_box.x, arc_box.y, arc_box.width, arc_box.height);
    }

    if (!fx_corner_radii_is_empty(&scene_buffer->corners)) {
      pixman_region32_t corners =
          create_corner_location_region(scene_buffer->corners, arc_box.x, arc_box.y, arc_box.width, arc_box.height);
      pixman_region32_subtract(opaque, opaque, &corners);
      pixman_region32_fini(&corners);
    }

    return;
  } else if (node->type == WLR_SCENE_NODE_SHADOW) {
    // TODO: test & handle case of blur sigma = 0 and color[3] = 1?
    return;
  } else if (node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR || node->type == WLR_SCENE_NODE_BLUR) {
    // Always transparent
    return;
  }

  pixman_region32_fini(opaque);
  pixman_region32_init_rect(opaque, x, y, width, height);
}

static void scene_node_opaque_region(
    const struct scene_effects* effects, struct wlr_scene_node* node, int x, int y, pixman_region32_t* opaque
) {
  const struct scene_presentation map = scene_presentation_transform(node);
  if (map.scale_x != 1 || map.scale_y != 1) {
    // Quads scale with presentation, but rendered radii retain their logical size.
    // Scaled corner exclusions cannot safely describe the resulting opaque region.
    if (node->type == WLR_SCENE_NODE_RECT) {
      const struct wlr_scene_rect* rect = wlr_scene_rect_from_node(node);
      if (!fx_corner_radii_is_empty(&rect->corners) || !fx_corner_radii_is_empty(&rect->clipped_region.corners)) {
        return;
      }
    } else if (
        node->type == WLR_SCENE_NODE_BUFFER && !fx_corner_radii_is_empty(&wlr_scene_buffer_from_node(node)->corners)
    ) {
      return;
    }
  }
  scene_node_logical_opaque_region(effects, node, x, y, opaque);
  if (!map.active) {
    return;
  }
  int lx, ly;
  wlr_scene_node_coords(node, &lx, &ly);
  pixman_region32_translate(opaque, lx - x, ly - y);
  scene_presentation_region(node, opaque, false);
  int cx = lx, cy = ly;
  for (struct wlr_scene_node* ancestor = node; ancestor != NULL;
       ancestor = ancestor->parent != NULL ? &ancestor->parent->node : NULL) {
    pixman_region32_t clip;
    pixman_region32_init(&clip);
    if (scene_node_logical_clip(ancestor, cx, cy, &clip)) {
      // Visibility clips enclose fractional edges; only their interior may occlude.
      scene_presentation_region(ancestor, &clip, false);
      pixman_region32_intersect(opaque, opaque, &clip);
    }
    pixman_region32_fini(&clip);
    cx -= ancestor->x;
    cy -= ancestor->y;
  }
  pixman_region32_translate(opaque, x - lx, y - ly);
}

static bool
scene_blur_node_effective(struct wlr_scene* scene, const struct wlr_scene_blur* blur, struct blur_data* effective);

struct scene_update_data {
  struct wlr_scene* scene;
  const struct scene_effects* effects;
  pixman_region32_t* visible;
  const pixman_region32_t* update_region;
  struct wlr_box update_box;
  struct wl_list* outputs;
  bool calculate_visibility;
  bool restack_xwayland_surfaces;
  bool seen_optimized_blur_consumer;

#if WLR_HAS_XWAYLAND
  struct wlr_xwayland_surface* restack_above;
#endif
};

static uint32_t region_area(const pixman_region32_t* region) {
  uint32_t area = 0;

  int nrects;
  pixman_box32_t* rects = pixman_region32_rectangles(region, &nrects);
  for (int i = 0; i < nrects; ++i) {
    area += (rects[i].x2 - rects[i].x1) * (rects[i].y2 - rects[i].y1);
  }

  return area;
}

static void scale_region(pixman_region32_t* region, float scale, bool round_up) {
  wlr_region_scale(region, region, scale);

  if (round_up && floor(scale) != scale) {
    wlr_region_expand(region, region, 1);
  }
}

struct render_data {
  enum wl_output_transform transform;
  float scale;
  struct wlr_box logical;
  int trans_width, trans_height;
  // Physical translation into a capture, applied after output scaling/rotation.
  int capture_x, capture_y;
  bool full_capture;
  float audio[FX_AUDIO_VALUES];

  struct wlr_scene_output* output;
  bool hdr;

  struct wlr_render_pass* render_pass;
  pixman_region32_t damage;
  struct render_list_entry* entries;
  int entry_count;
  bool shadow_capture;
  bool suppress_sample;
  // Rendering an unfiltered effect capture: in-place slots do not run and
  // capture composites use the capture role's history.
  bool effect_capture;
  bool include_capture_effects;
  // An earlier composition this frame emitted output_sample.
  bool sampled_earlier;
  bool capture_exclusion;
  // Replay native lower layers for blur without sampling or advancing feedback.
  const void* backdrop_group;
  const void* workspace_group;
  bool workspace_second, workspace_same;
  // The scene's effect state for this frame, NULL when it has none. Nothing may
  // add or remove slots while entries render: output_sample listeners run then.
  struct scene_effects* effects;
  // A transient effect draws on this output this frame: any scene-wide one, or a bounded one in the render list.
  bool transient_effects;
  // A persistent effect draws on this output this frame: veto scanout and keep effect buffers.
  bool persistent_visible;
  bool has_optimized_blur_consumer;
};

static void logical_to_buffer_coords(pixman_region32_t* region, const struct render_data* data, bool round_up) {
  enum wl_output_transform transform = wlr_output_transform_invert(data->transform);
  scale_region(region, data->scale, round_up);
  wlr_region_transform(region, region, transform, data->trans_width, data->trans_height);
  pixman_region32_translate(region, data->capture_x, data->capture_y);
}

// Like logical_to_buffer_coords, but a physical pixel belongs to the result only when its center lies inside the
// region: each edge rounds to the nearest pixel instead of outward.
static void logical_to_buffer_pixel_centers(pixman_region32_t* region, const struct render_data* data) {
  int count = 0;
  const pixman_box32_t* rects = pixman_region32_rectangles(region, &count);
  pixman_region32_t scaled;
  pixman_region32_init(&scaled);
  for (int i = 0; i < count; i++) {
    const int x1 = (int)round(rects[i].x1 * data->scale);
    const int y1 = (int)round(rects[i].y1 * data->scale);
    const int x2 = (int)round(rects[i].x2 * data->scale);
    const int y2 = (int)round(rects[i].y2 * data->scale);
    if (x2 > x1 && y2 > y1) {
      pixman_region32_union_rect(&scaled, &scaled, x1, y1, x2 - x1, y2 - y1);
    }
  }
  pixman_region32_fini(region);
  *region = scaled;
  enum wl_output_transform transform = wlr_output_transform_invert(data->transform);
  wlr_region_transform(region, region, transform, data->trans_width, data->trans_height);
  pixman_region32_translate(region, data->capture_x, data->capture_y);
}

static void output_to_buffer_coords(pixman_region32_t* damage, struct wlr_output* output) {
  int width, height;
  wlr_output_transformed_resolution(output, &width, &height);

  wlr_region_transform(damage, damage, wlr_output_transform_invert(output->transform), width, height);
}

static int scale_length(int length, int offset, float scale) {
  return round((offset + length) * scale) - round(offset * scale);
}

static void scale_box(struct wlr_box* box, float scale) {
  box->width = scale_length(box->width, box->x, scale);
  box->height = scale_length(box->height, box->y, scale);
  box->x = round(box->x * scale);
  box->y = round(box->y * scale);
}

static void transform_output_box(struct wlr_box* box, const struct render_data* data) {
  enum wl_output_transform transform = wlr_output_transform_invert(data->transform);
  bool touches_right = box->width > 0 && box->x + box->width == data->logical.width;
  bool touches_bottom = box->height > 0 && box->y + box->height == data->logical.height;
  scale_box(box, data->scale);

  // Effective resolution truncates the physical size divided by scale. When
  // that logical edge scales back one pixel short, give it the output's exact
  // physical edge. The output damage region remains the final clip.
  if (touches_right) {
    box->width = data->trans_width - box->x;
  }
  if (touches_bottom) {
    box->height = data->trans_height - box->y;
  }
  wlr_box_transform(box, box, transform, data->trans_width, data->trans_height);
  box->x += data->capture_x;
  box->y += data->capture_y;
}

static struct wlr_fbox node_output_box(
    const struct wlr_box* box, const struct render_data* data, const struct scene_presentation* presentation
) {
  struct wlr_box logical = *box;
  logical.x += data->logical.x;
  logical.y += data->logical.y;
  struct wlr_fbox presented = presentation_box(&logical, presentation);
  presented.x -= data->logical.x;
  presented.y -= data->logical.y;
  const bool touches_right = presented.width > 0 && presented.x + presented.width == data->logical.width;
  const bool touches_bottom = presented.height > 0 && presented.y + presented.height == data->logical.height;
  presented.x *= data->scale;
  presented.y *= data->scale;
  presented.width *= data->scale;
  presented.height *= data->scale;
  // Match transform_output_box's last output pixel for both coverage and sampling.
  if (touches_right) {
    presented.width = data->trans_width - presented.x;
  }
  if (touches_bottom) {
    presented.height = data->trans_height - presented.y;
  }
  return presented;
}

static void transform_node_box(struct wlr_box* box, const struct render_data* data, struct wlr_scene_node* node) {
  const struct scene_presentation map = scene_presentation_transform(node);
  if (!map.active) {
    transform_output_box(box, data);
    return;
  }
  const struct wlr_fbox presented = node_output_box(box, data, &map);
  const int x = round(presented.x);
  const int y = round(presented.y);
  *box = (struct wlr_box){
      x,
      y,
      round(presented.x + presented.width) - x,
      round(presented.y + presented.height) - y,
  };
  wlr_box_transform(box, box, wlr_output_transform_invert(data->transform), data->trans_width, data->trans_height);
  box->x += data->capture_x;
  box->y += data->capture_y;
}

static struct wlr_fbox node_sampling_box(
    const struct wlr_box* box, const struct render_data* data, const struct scene_presentation* presentation
) {
  struct wlr_fbox sampled = node_output_box(box, data, presentation);
  wlr_fbox_transform(
      &sampled, &sampled, wlr_output_transform_invert(data->transform), data->trans_width, data->trans_height
  );
  sampled.x += data->capture_x;
  sampled.y += data->capture_y;
  return sampled;
}

// Cached visibility uses enclosing logical pixels. Apply the actual clips at
// physical resolution so that fractional edges cannot leak into adjacent trees.
static void
scene_presentation_clip(struct wlr_scene_node* node, const struct render_data* data, pixman_region32_t* region) {
  int lx, ly;
  wlr_scene_node_coords(node, &lx, &ly);
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    pixman_region32_t logical, physical;
    pixman_region32_init(&logical);
    pixman_region32_init(&physical);
    if (scene_node_logical_clip(node, lx, ly, &logical)) {
      int count;
      const pixman_box32_t* rects = pixman_region32_rectangles(&logical, &count);
      for (int i = 0; i < count; ++i) {
        struct wlr_box box = {
            rects[i].x1 - data->logical.x,
            rects[i].y1 - data->logical.y,
            rects[i].x2 - rects[i].x1,
            rects[i].y2 - rects[i].y1,
        };
        transform_node_box(&box, data, node);
        pixman_region32_union_rect(&physical, &physical, box.x, box.y, box.width, box.height);
      }
      pixman_region32_intersect(region, region, &physical);
    }
    pixman_region32_fini(&physical);
    pixman_region32_fini(&logical);
    lx -= node->x;
    ly -= node->y;
  }
}

static void scene_output_damage(struct wlr_scene_output* scene_output, const pixman_region32_t* damage) {
  struct wlr_output* output = scene_output->output;

  pixman_region32_t clipped;
  pixman_region32_init(&clipped);
  pixman_region32_intersect_rect(&clipped, damage, 0, 0, output->width, output->height);

  if (!pixman_region32_empty(&clipped)) {
    wlr_output_schedule_frame(scene_output->output);
    wlr_damage_ring_add(&scene_output->damage_ring, &clipped);

    pixman_region32_union(&scene_output->pending_commit_damage, &scene_output->pending_commit_damage, &clipped);
  }

  pixman_region32_fini(&clipped);
}

static void scene_output_damage_whole(struct wlr_scene_output* scene_output) {
  struct wlr_output* output = scene_output->output;

  pixman_region32_t damage;
  pixman_region32_init_rect(&damage, 0, 0, output->width, output->height);
  scene_output_damage(scene_output, &damage);
  pixman_region32_fini(&damage);
}

static void scene_damage_outputs(struct wlr_scene* scene, const pixman_region32_t* damage) {
  if (pixman_region32_empty(damage)) {
    return;
  }

  struct wlr_scene_output* scene_output;
  wl_list_for_each(scene_output, &scene->outputs, link) {
    pixman_region32_t output_damage;
    pixman_region32_init(&output_damage);
    pixman_region32_copy(&output_damage, damage);
    pixman_region32_translate(&output_damage, -scene_output->x, -scene_output->y);
    scale_region(&output_damage, scene_output->output->scale, true);
    output_to_buffer_coords(&output_damage, scene_output->output);
    scene_output_damage(scene_output, &output_damage);
    pixman_region32_fini(&output_damage);
  }
}

static void update_node_update_outputs(
    struct wlr_scene_node* node, struct wl_list* outputs, struct wlr_scene_output* ignore,
    struct wlr_scene_output* force
) {
  if (node->type != WLR_SCENE_NODE_BUFFER) {
    return;
  }

  struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(node);

  uint32_t largest_overlap = 0;
  struct wlr_scene_output* old_primary_output = scene_buffer->primary_output;
  scene_buffer->primary_output = NULL;

  size_t count = 0;
  uint64_t active_outputs = 0;

  if (!pixman_region32_empty(&node->visible)) {
    struct wlr_scene_output* scene_output;

    // Compute the region covered by all outputs, then intersect with the
    // node's visible region
    pixman_region32_t visible;
    pixman_region32_init(&visible);
    wl_list_for_each(scene_output, outputs, link) {
      int width, height;
      wlr_output_effective_resolution(scene_output->output, &width, &height);
      pixman_region32_union_rect(&visible, &visible, scene_output->x, scene_output->y, width, height);
    }
    pixman_region32_intersect(&visible, &visible, &node->visible);
    uint32_t visible_area = region_area(&visible);
    pixman_region32_fini(&visible);

    // let's update the outputs in two steps:
    //  - the primary outputs
    //  - the enter/leave signals
    // This ensures that the enter/leave signals can rely on the primary output
    // to have a reasonable value. Otherwise, they may get a value that's in
    // the middle of a calculation.
    wl_list_for_each(scene_output, outputs, link) {
      if (scene_output == ignore) {
        continue;
      }

      if (!scene_output->output->enabled) {
        continue;
      }

      struct wlr_box output_box = {
          .x = scene_output->x,
          .y = scene_output->y,
      };
      wlr_output_effective_resolution(scene_output->output, &output_box.width, &output_box.height);

      pixman_region32_t intersection;
      pixman_region32_init(&intersection);
      pixman_region32_intersect_rect(
          &intersection, &node->visible, output_box.x, output_box.y, output_box.width, output_box.height
      );
      uint32_t overlap = region_area(&intersection);
      pixman_region32_fini(&intersection);

      // If the overlap accounts for 10% of the visible node area or less,
      // ignore this output
      if (overlap > 0.1 * visible_area) {
        if (overlap >= largest_overlap) {
          largest_overlap = overlap;
          scene_buffer->primary_output = scene_output;
        }

        active_outputs |= 1ull << scene_output->index;
        count++;
      }
    }
  }

  uint64_t old_active = scene_buffer->active_outputs;
  scene_buffer->active_outputs = active_outputs;

  struct wlr_scene_output* scene_output;
  wl_list_for_each(scene_output, outputs, link) {
    uint64_t mask = 1ull << scene_output->index;
    bool intersects = active_outputs & mask;
    bool intersects_before = old_active & mask;

    if (intersects && !intersects_before) {
      wl_signal_emit_mutable(&scene_buffer->events.output_enter, scene_output);
    } else if (!intersects && intersects_before) {
      wl_signal_emit_mutable(&scene_buffer->events.output_leave, scene_output);
    }
  }

  // if there are active outputs on this node, we should always have a primary
  // output
  assert(!scene_buffer->active_outputs || scene_buffer->primary_output);

  // Skip output update event if nothing was updated
  if (old_active == active_outputs
      && (!force || ((1ull << force->index) & ~active_outputs))
      && old_primary_output == scene_buffer->primary_output) {
    return;
  }

  struct wlr_scene_output* outputs_array[64];
  struct wlr_scene_outputs_update_event event = {
      .active = outputs_array,
      .size = count,
  };

  size_t i = 0;
  wl_list_for_each(scene_output, outputs, link) {
    if (~active_outputs & (1ull << scene_output->index)) {
      continue;
    }

    assert(i < count);
    outputs_array[i++] = scene_output;
  }

  wl_signal_emit_mutable(&scene_buffer->events.outputs_update, &event);
}

#if WLR_HAS_XWAYLAND
static struct wlr_xwayland_surface* scene_node_try_get_managed_xwayland_surface(struct wlr_scene_node* node) {
  if (node->type != WLR_SCENE_NODE_BUFFER) {
    return NULL;
  }

  struct wlr_scene_buffer* buffer_node = wlr_scene_buffer_from_node(node);
  struct wlr_scene_surface* surface_node = wlr_scene_surface_try_from_buffer(buffer_node);
  if (!surface_node) {
    return NULL;
  }

  struct wlr_xwayland_surface* xwayland_surface = wlr_xwayland_surface_try_from_wlr_surface(surface_node->surface);
  if (!xwayland_surface || xwayland_surface->override_redirect) {
    return NULL;
  }

  return xwayland_surface;
}

static void restack_xwayland_surface(struct wlr_scene_node* node, struct wlr_box* box, struct scene_update_data* data) {
  struct wlr_xwayland_surface* xwayland_surface = scene_node_try_get_managed_xwayland_surface(node);
  if (!xwayland_surface) {
    return;
  }

  // ensure this node is entirely inside the update region. If not, we can't
  // restack this node since we're not considering the whole thing.
  if (wlr_box_contains_box(&data->update_box, box)) {
    if (data->restack_above) {
      wlr_xwayland_surface_restack(xwayland_surface, data->restack_above, XCB_STACK_MODE_BELOW);
    } else {
      wlr_xwayland_surface_restack(xwayland_surface, NULL, XCB_STACK_MODE_ABOVE);
    }
  }

  data->restack_above = xwayland_surface;
}
#endif

static bool scene_node_update_iterator(
    struct wlr_scene_node* node, int lx, int ly, const pixman_region32_t* acc_clip, void* _data
) {
  struct scene_update_data* data = _data;

  if (node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
    struct wlr_scene_optimized_blur* scene_blur = wlr_scene_optimized_blur_from_node(node);
    if (scene_blur->dirty && data->seen_optimized_blur_consumer) {
      // Restore the visible region back to default, without any opaque
      // regions. This ensures that all nodes below are fully re-rendered
      // and not culled by above nodes.
      pixman_region32_clear(data->visible);
      pixman_region32_copy(data->visible, data->update_region);
    }
  }

  struct wlr_box box = {.x = lx, .y = ly};
  scene_node_get_size(node, &box.width, &box.height);

  // Occluders never cull an effect input whose shader may sample covered texels, or a freeze-history effect
  // that must still capture its initial frame even when an opaque held snapshot sits above the node.
  struct scene_animation* animation = NULL;
  if (data->effects != NULL
      && (data->effects->persistent > 0 || data->effects->bounded > 0 || data->effects->transient > 0)) {
    animation = effect_over_node(node);
  }
  bool freeze_history = false;
  if (animation != NULL) {
    for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
      if (animation->shaders[slot] != NULL && animation->parameters[slot].freeze_history) {
        freeze_history = true;
        break;
      }
    }
  }
  const bool keep_input = animation != NULL && (animation->full_damage_box || freeze_history);
  pixman_region32_subtract(&node->visible, &node->visible, data->update_region);
  pixman_region32_union(&node->visible, &node->visible, keep_input ? data->update_region : data->visible);
  struct wlr_box presented = box;
  scene_presentation_bounds(node, &presented);
  pixman_region32_intersect_rect(
      &node->visible, &node->visible, presented.x, presented.y, presented.width, presented.height
  );

  if (acc_clip != NULL) {
    // An ancestor tree clips this node. Folding the clip into the visible
    // region contains rendering, damage, output membership, frame callbacks
    // and dmabuf feedback in one place.
    pixman_region32_intersect(&node->visible, &node->visible, acc_clip);
  }

  if (node->type == WLR_SCENE_NODE_BLUR && pixman_region32_not_empty(&node->visible)) {
    const struct wlr_scene_blur* blur = wlr_scene_blur_from_node(node);
    if (blur->should_only_blur_bottom_layer && scene_blur_node_effective(data->scene, blur, NULL)) {
      data->seen_optimized_blur_consumer = true;
    }
  }

  if (data->calculate_visibility) {
    pixman_region32_t opaque;
    pixman_region32_init(&opaque);
    scene_node_opaque_region(data->effects, node, lx, ly, &opaque);
    if (acc_clip != NULL) {
      // Clipped away opaque content must not cull nodes below it.
      pixman_region32_intersect(&opaque, &opaque, acc_clip);
    }
    pixman_region32_subtract(data->visible, data->visible, &opaque);
    pixman_region32_fini(&opaque);
  }

  update_node_update_outputs(node, data->outputs, NULL, NULL);
#if WLR_HAS_XWAYLAND
  if (data->restack_xwayland_surfaces) {
    restack_xwayland_surface(node, &box, data);
  }
#endif

  return false;
}

static void scene_node_visibility(struct wlr_scene_node* node, pixman_region32_t* visible) {
  if (!node->enabled) {
    return;
  }

  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_tree* scene_tree = wlr_scene_tree_from_node(node);
    struct wlr_scene_node* child;
    wl_list_for_each(child, &scene_tree->children, link) { scene_node_visibility(child, visible); }
    return;
  }

  pixman_region32_union(visible, visible, &node->visible);
}

bool wlr_scene_node_visible_in_box(struct wlr_scene_node* node, const struct wlr_box* box) {
  if (node == NULL) {
    return false;
  }
  pixman_region32_t visible;
  pixman_region32_init(&visible);
  scene_node_visibility(node, &visible);
  pixman_region32_intersect_rect(&visible, &visible, box->x, box->y, box->width, box->height);
  const bool result = pixman_region32_not_empty(&visible);
  pixman_region32_fini(&visible);
  return result;
}

static void scene_node_bounds(struct wlr_scene_node* node, int x, int y, pixman_region32_t* visible) {
  if (!node->enabled) {
    return;
  }

  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_tree* scene_tree = wlr_scene_tree_from_node(node);
    struct wlr_scene_node* child;
    wl_list_for_each(child, &scene_tree->children, link) {
      scene_node_bounds(child, x + child->x, y + child->y, visible);
    }
    return;
  }

  int width, height;
  scene_node_get_size(node, &width, &height);
  int lx, ly;
  wlr_scene_node_coords(node, &lx, &ly);
  struct wlr_box box = {lx, ly, width, height};
  scene_presentation_bounds(node, &box);
  pixman_region32_union_rect(visible, visible, box.x + x - lx, box.y + y - ly, box.width, box.height);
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

static bool node_belongs_to(struct wlr_scene_node* node, struct wlr_scene_node* ancestor);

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
static void scene_lights_sync(struct scene_effects* effects, struct wlr_scene_node* node) {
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

static void scene_update_region(struct wlr_scene* scene, const pixman_region32_t* update_region) {
  pixman_region32_t visible;
  pixman_region32_init(&visible);
  pixman_region32_copy(&visible, update_region);

  struct pixman_box32* region_box = pixman_region32_extents(update_region);
  struct scene_update_data data = {
      .scene = scene,
      .effects = scene_effects_get(scene, false),
      .visible = &visible,
      .update_region = update_region,
      .update_box =
          {
              .x = region_box->x1,
              .y = region_box->y1,
              .width = region_box->x2 - region_box->x1,
              .height = region_box->y2 - region_box->y1,
          },
      .outputs = &scene->outputs,
      .calculate_visibility = scene->calculate_visibility,
      .restack_xwayland_surfaces = scene->restack_xwayland_surfaces,
  };

  // update node visibility and output enter/leave events
  scene_nodes_in_box(&scene->tree.node, &data.update_box, scene_node_update_iterator, &data);

  pixman_region32_fini(&visible);
}

static void
scene_node_cleanup_when_disabled(struct wlr_scene_node* node, bool xwayland_restack, struct wl_list* outputs) {
  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_tree* scene_tree = wlr_scene_tree_from_node(node);
    struct wlr_scene_node* child;
    wl_list_for_each(child, &scene_tree->children, link) {
      if (!child->enabled) {
        continue;
      }

      scene_node_cleanup_when_disabled(child, xwayland_restack, outputs);
    }
    return;
  }

  pixman_region32_clear(&node->visible);
  update_node_update_outputs(node, outputs, NULL, NULL);

#if WLR_HAS_XWAYLAND
  if (xwayland_restack) {
    struct wlr_xwayland_surface* xwayland_surface = scene_node_try_get_managed_xwayland_surface(node);
    if (!xwayland_surface || !xwayland_surface->surface->mapped) {
      return;
    }

    wlr_xwayland_surface_restack(xwayland_surface, NULL, XCB_STACK_MODE_BELOW);
  }
#endif
}

// The largest expand among the enabled descendants of `node`.
static int scene_subtree_effect_expand(struct wlr_scene_node* node) {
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

static int scene_node_effect_expand(struct wlr_scene_node* node) {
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
static int scene_effects_max_expand(struct scene_effects* effects) {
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
static int scene_node_drawn_expand(struct wlr_scene_node* node) {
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

/**
 * Updates the nodes visibility, xwayland restacking, send leave/enter events
 * and damages the screen. The damage region is used to not only damage the
 * screen, but to direct the update logic to only update certain parts of the
 * screen and not the whole thing. If a NULL damage is given, the damage is
 * assumed to be the previous nodes visibility.
 *
 * Currently, the only usage for an explicit damage is for update scenarios where
 * the scene node might be enabled/disabled. If the scene node is disabled, the
 * update logic will ignore the node. This is normally desirable as most update
 * scenarios like updating the color or whatever. However, it's not what we want
 * when disabling the node. Note that reparenting the node could lead to the node
 * being reparented to a disabled super tree.
 */
static void scene_node_update(struct wlr_scene_node* node, pixman_region32_t* damage) {
  scene_node_note_update(node);
  struct wlr_scene* scene = scene_node_get_root(node);
  struct scene_effects* effects = NULL;

  int x, y;
  if (!wlr_scene_node_coords(node, &x, &y)) {
    // We assume explicit damage on a disabled tree means the node was just
    // disabled.
    if (damage) {
      effects = scene_effects_get(scene, false);
      scene_lights_sync(effects, node);
      scene_node_cleanup_when_disabled(node, scene->restack_xwayland_surfaces, &scene->outputs);

      if (effects != NULL) {
        const int expand = scene_node_drawn_expand(node);
        if (expand > 0) {
          wlr_region_expand(damage, damage, expand);
        }
      }

      scene_update_region(scene, damage);
      scene_damage_outputs(scene, damage);
      pixman_region32_fini(damage);
    }

    return;
  }
  effects = scene_effects_get(scene, false);

  pixman_region32_t visible;
  if (!damage) {
    pixman_region32_init(&visible);
    scene_node_visibility(node, &visible);
    damage = &visible;
  }

  // Preserve old visibility before light updates recalculate it for the moving subtree.
  scene_lights_sync(effects, node);

  pixman_region32_t update_region;
  pixman_region32_init(&update_region);
  pixman_region32_copy(&update_region, damage);
  TRACY_ZONE_START_N("scene_node_bounds");
  scene_node_bounds(node, x, y, &update_region);
  TRACY_ZONE_END;
  if (effects != NULL) {
    const int expand = scene_node_drawn_expand(node);
    if (expand > 0) {
      wlr_region_expand(&update_region, &update_region, expand);
      wlr_region_expand(damage, damage, expand);
    }
  }

  scene_update_region(scene, &update_region);
  pixman_region32_fini(&update_region);

  scene_node_visibility(node, damage);
  scene_damage_outputs(scene, damage);
  pixman_region32_fini(damage);
}

// Damages the node's drawn bounds, including any expand margin, on every
// output. Persistent effects change only what they draw. `min_expand` keeps
// a margin the node's slots drew before they changed.
static void scene_effect_damage(struct wlr_scene_node* node, int min_expand) {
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
  scene_damage_outputs(scene_node_get_root(node), &bounds);
  pixman_region32_fini(&bounds);
}

static void scene_effect_damage_subtree(struct wlr_scene_node* node) {
  struct scene_animation* animation = scene_animation_get(node);
  if (animation != NULL) {
    scene_effect_damage(node, animation_expand(animation));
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
static void scene_effect_damage_margins(struct wlr_scene_node* node) {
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

static bool parameters_equal(const struct fx_animation_parameters* a, const struct fx_animation_parameters* b) {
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
  if (previous != shader || restarted) {
    fx_animation_history_reset(&animation->histories[slot]);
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
    scene_effect_damage(node, previous_expand);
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
    scene_effect_damage(node, previous_expand);
    scene_node_update(node, NULL);
  } else {
    scene_effect_damage(node, previous_expand);
  }
}

void wlr_scene_node_clear_animations(struct wlr_scene_node* node) {
  struct scene_animation* animation = scene_animation_get(node);
  if (animation != NULL) {
    scene_node_note_update(node);
    const bool transient = animation->transient;
    if (!transient) {
      scene_effect_damage(node, 0);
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

void wlr_scene_tree_set_clip(struct wlr_scene_tree* tree, const struct wlr_box* box) {
  struct wlr_box new_clip = box != NULL ? *box : (struct wlr_box){0};
  struct scene_tree_clip* clip = scene_tree_clip_try_get(tree);

  if (wlr_box_empty(&new_clip)) {
    if (clip == NULL) {
      return;
    }
    scene_tree_clip_addon_destroy(&clip->addon);
  } else if (clip != NULL) {
    if (wlr_box_equal(&clip->box, &new_clip)) {
      return;
    }
    clip->box = new_clip;
  } else {
    clip = calloc(1, sizeof(*clip));
    if (clip == NULL) {
      wlr_log(WLR_ERROR, "Failed to allocate scene tree clip");
      return;
    }
    clip->box = new_clip;
    wlr_addon_init(&clip->addon, &tree->node.addons, &scene_tree_clip_addon_impl, &scene_tree_clip_addon_impl);
  }

  scene_node_update(&tree->node, NULL);
}

bool wlr_scene_node_set_clip_region(struct wlr_scene_node* node, const pixman_region32_t* region) {
  struct scene_node_clip* clip = scene_node_clip_try_get(node);
  if (region == NULL) {
    if (clip == NULL) {
      return true;
    }
    scene_node_clip_addon_destroy(&clip->addon);
  } else {
    if (clip != NULL && pixman_region32_equal(&clip->region, region)) {
      return true;
    }
    pixman_region32_t copy;
    pixman_region32_init(&copy);
    if (!pixman_region32_copy(&copy, region)) {
      pixman_region32_fini(&copy);
      return false;
    }
    if (clip == NULL) {
      clip = calloc(1, sizeof(*clip));
      if (clip == NULL) {
        pixman_region32_fini(&copy);
        return false;
      }
      pixman_region32_init(&clip->region);
      wlr_addon_init(&clip->addon, &node->addons, &scene_node_clip_addon_impl, &scene_node_clip_addon_impl);
    }
    pixman_region32_fini(&clip->region);
    clip->region = copy;
  }
  scene_node_update(node, NULL);
  return true;
}

const pixman_region32_t* wlr_scene_node_get_clip_region(const struct wlr_scene_node* node) {
  struct scene_node_clip* clip = scene_node_clip_try_get(node);
  return clip != NULL ? &clip->region : NULL;
}

struct wlr_scene_rect*
wlr_scene_rect_create(struct wlr_scene_tree* parent, int width, int height, const float color[static 4]) {
  assert(parent);
  assert(width >= 0 && height >= 0);

  struct wlr_scene_rect* scene_rect = calloc(1, sizeof(*scene_rect));
  if (scene_rect == NULL) {
    return NULL;
  }
  scene_node_init(&scene_rect->node, WLR_SCENE_NODE_RECT, parent);

  scene_rect->width = width;
  scene_rect->height = height;
  memcpy(scene_rect->color, color, sizeof(scene_rect->color));
  scene_rect->corners = (struct fx_corner_radii){0};
  scene_rect->accepts_input = true;
  scene_rect->clipped_region = clipped_region_get_default();

  scene_node_update(&scene_rect->node, NULL);

  return scene_rect;
}

void wlr_scene_rect_set_size(struct wlr_scene_rect* rect, int width, int height) {
  if (rect->width == width && rect->height == height) {
    return;
  }

  assert(width >= 0 && height >= 0);

  rect->width = width;
  rect->height = height;
  scene_node_update(&rect->node, NULL);
}

void wlr_scene_rect_set_color(struct wlr_scene_rect* rect, const float color[static 4]) {
  if (memcmp(rect->color, color, sizeof(rect->color)) == 0) {
    return;
  }

  memcpy(rect->color, color, sizeof(rect->color));
  scene_node_update(&rect->node, NULL);
}

struct wlr_scene_border* wlr_scene_border_create(
    struct wlr_scene_tree* parent, const float inner_color[static 4], const float outer_color[static 4]
) {
  assert(parent);

  struct wlr_scene_border* border = calloc(1, sizeof(*border));
  if (border == NULL) {
    return NULL;
  }
  scene_node_init(&border->node, WLR_SCENE_NODE_BORDER, parent);
  memcpy(border->inner_color, inner_color, sizeof(border->inner_color));
  memcpy(border->outer_color, outer_color, sizeof(border->outer_color));
  border->clipped_region = clipped_region_get_default();
  scene_node_update(&border->node, NULL);
  return border;
}

void wlr_scene_border_set_geometry(
    struct wlr_scene_border* border, int width, int height, int inner_width, int outer_width,
    struct clipped_region clipped_region, struct fx_corner_radii seam_corners, struct fx_corner_radii outer_corners
) {
  assert(width >= 0 && height >= 0);
  assert(inner_width >= 0 && outer_width >= 0);
  assert(!clipped_region.inside);
  if (border->width == width
      && border->height == height
      && border->inner_width == inner_width
      && border->outer_width == outer_width
      && fx_corner_radii_eq(border->clipped_region.corners, clipped_region.corners)
      && fx_corner_radii_eq(border->seam_corners, seam_corners)
      && fx_corner_radii_eq(border->outer_corners, outer_corners)
      && wlr_box_equal(&border->clipped_region.area, &clipped_region.area)) {
    return;
  }

  border->width = width;
  border->height = height;
  border->inner_width = inner_width;
  border->outer_width = outer_width;
  border->clipped_region = clipped_region;
  border->seam_corners = seam_corners;
  border->outer_corners = outer_corners;
  scene_node_update(&border->node, NULL);
}

void wlr_scene_border_set_colors(
    struct wlr_scene_border* border, const float inner_color[static 4], const float outer_color[static 4]
) {
  if (memcmp(border->inner_color, inner_color, sizeof(border->inner_color)) == 0
      && memcmp(border->outer_color, outer_color, sizeof(border->outer_color)) == 0) {
    return;
  }

  memcpy(border->inner_color, inner_color, sizeof(border->inner_color));
  memcpy(border->outer_color, outer_color, sizeof(border->outer_color));
  scene_node_update(&border->node, NULL);
}

static void scene_buffer_handle_buffer_release(struct wl_listener* listener, void* data) {
  struct wlr_scene_buffer* scene_buffer = wl_container_of(listener, scene_buffer, buffer_release);

  scene_buffer->buffer = NULL;
  wl_list_remove(&scene_buffer->buffer_release.link);
  wl_list_init(&scene_buffer->buffer_release.link);
}

static void scene_buffer_set_buffer(struct wlr_scene_buffer* scene_buffer, struct wlr_buffer* buffer) {
  wl_list_remove(&scene_buffer->buffer_release.link);
  wl_list_init(&scene_buffer->buffer_release.link);
  if (scene_buffer->own_buffer) {
    wlr_buffer_unlock(scene_buffer->buffer);
  }
  scene_buffer->buffer = NULL;
  scene_buffer->own_buffer = false;
  scene_buffer->buffer_width = scene_buffer->buffer_height = 0;
  scene_buffer->buffer_is_opaque = false;

  if (!buffer) {
    return;
  }

  scene_buffer->own_buffer = true;
  scene_buffer->buffer = wlr_buffer_lock(buffer);
  scene_buffer->buffer_width = buffer->width;
  scene_buffer->buffer_height = buffer->height;
  scene_buffer->buffer_is_opaque = wlr_buffer_is_opaque(buffer);

  scene_buffer->buffer_release.notify = scene_buffer_handle_buffer_release;
  wl_signal_add(&buffer->events.release, &scene_buffer->buffer_release);
}

static void scene_buffer_handle_renderer_destroy(struct wl_listener* listener, void* data) {
  struct wlr_scene_buffer* scene_buffer = wl_container_of(listener, scene_buffer, renderer_destroy);
  scene_buffer_set_texture(scene_buffer, NULL);
}

static void scene_buffer_set_texture(struct wlr_scene_buffer* scene_buffer, struct wlr_texture* texture) {
  wl_list_remove(&scene_buffer->renderer_destroy.link);
  wlr_texture_destroy(scene_buffer->texture);
  scene_buffer->texture = texture;

  if (texture != NULL) {
    scene_buffer->renderer_destroy.notify = scene_buffer_handle_renderer_destroy;
    wl_signal_add(&texture->renderer->events.destroy, &scene_buffer->renderer_destroy);
  } else {
    wl_list_init(&scene_buffer->renderer_destroy.link);
  }
}

static void scene_buffer_set_wait_timeline(
    struct wlr_scene_buffer* scene_buffer, struct wlr_drm_syncobj_timeline* timeline, uint64_t point
) {
  wlr_drm_syncobj_timeline_unref(scene_buffer->wait_timeline);
  if (timeline != NULL) {
    scene_buffer->wait_timeline = wlr_drm_syncobj_timeline_ref(timeline);
    scene_buffer->wait_point = point;
  } else {
    scene_buffer->wait_timeline = NULL;
    scene_buffer->wait_point = 0;
  }
}

inline void wlr_scene_rect_set_corner_radius(struct wlr_scene_rect* rect, int corner_radius) {
  wlr_scene_rect_set_corner_radii(rect, corner_radii_all(corner_radius));
}

void wlr_scene_rect_set_corner_radii(struct wlr_scene_rect* rect, struct fx_corner_radii corners) {
  if (fx_corner_radii_eq(rect->corners, corners)) {
    return;
  }

  rect->corners = corners;
  scene_node_update(&rect->node, NULL);
}

void wlr_scene_rect_set_clipped_region(struct wlr_scene_rect* rect, struct clipped_region clipped_region) {
  if (rect->clipped_region.inside == clipped_region.inside
      && fx_corner_radii_eq(rect->clipped_region.corners, clipped_region.corners)
      && wlr_box_equal(&rect->clipped_region.area, &clipped_region.area)) {
    return;
  }

  rect->clipped_region = clipped_region;
  scene_node_update(&rect->node, NULL);
}

struct wlr_scene_shadow* wlr_scene_shadow_create(
    struct wlr_scene_tree* parent, int width, int height, int corner_radius, float blur_sigma,
    const float color[static 4]
) {
  struct wlr_scene_shadow* scene_shadow = calloc(1, sizeof(*scene_shadow));
  if (scene_shadow == NULL) {
    return NULL;
  }
  assert(parent);
  scene_node_init(&scene_shadow->node, WLR_SCENE_NODE_SHADOW, parent);

  scene_shadow->width = width;
  scene_shadow->height = height;
  scene_shadow->corner_radius = corner_radius;
  scene_shadow->blur_sigma = blur_sigma;
  memcpy(scene_shadow->color, color, sizeof(scene_shadow->color));
  scene_shadow->clipped_region = clipped_region_get_default();

  scene_node_update(&scene_shadow->node, NULL);

  return scene_shadow;
}

void wlr_scene_shadow_set_size(struct wlr_scene_shadow* shadow, int width, int height) {
  if (shadow->width == width && shadow->height == height) {
    return;
  }

  shadow->width = width;
  shadow->height = height;
  scene_node_update(&shadow->node, NULL);
}

void wlr_scene_shadow_set_corner_radius(struct wlr_scene_shadow* shadow, int corner_radius) {
  if (shadow->corner_radius == corner_radius) {
    return;
  }

  shadow->corner_radius = corner_radius;
  scene_node_update(&shadow->node, NULL);
}

void wlr_scene_shadow_set_blur_sigma(struct wlr_scene_shadow* shadow, float blur_sigma) {
  if (shadow->blur_sigma == blur_sigma) {
    return;
  }

  shadow->blur_sigma = blur_sigma;
  scene_node_update(&shadow->node, NULL);
}

void wlr_scene_shadow_set_color(struct wlr_scene_shadow* shadow, const float color[static 4]) {
  if (memcmp(shadow->color, color, sizeof(shadow->color)) == 0) {
    return;
  }

  memcpy(shadow->color, color, sizeof(shadow->color));
  scene_node_update(&shadow->node, NULL);
}

void wlr_scene_shadow_set_clipped_region(struct wlr_scene_shadow* shadow, struct clipped_region clipped_region) {
  if (shadow->clipped_region.inside == clipped_region.inside
      && fx_corner_radii_eq(shadow->clipped_region.corners, clipped_region.corners)
      && wlr_box_equal(&shadow->clipped_region.area, &clipped_region.area)) {
    return;
  }

  shadow->clipped_region = clipped_region;
  scene_node_update(&shadow->node, NULL);
}

static void mark_all_optimized_blur_nodes_dirty(struct wlr_scene_node* node) {
  if (node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
    struct wlr_scene_optimized_blur* scene_blur = wlr_scene_optimized_blur_from_node(node);
    wlr_scene_optimized_blur_mark_dirty(scene_blur);
  } else if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_tree* scene_tree = wlr_scene_tree_from_node(node);
    struct wlr_scene_node* child;
    wl_list_for_each(child, &scene_tree->children, link) { mark_all_optimized_blur_nodes_dirty(child); }
  }
}

struct wlr_scene_blur* wlr_scene_blur_create(struct wlr_scene_tree* parent, int width, int height) {
  struct wlr_scene_blur* blur = calloc(1, sizeof(*blur));
  if (blur == NULL) {
    return NULL;
  }
  assert(parent);
  scene_node_init(&blur->node, WLR_SCENE_NODE_BLUR, parent);

  blur->alpha = 1.0f;
  blur->ignore_alpha = 0.0f;
  blur->strength = 1.0f;
  blur->clipped_region = (struct clipped_region){0};
  blur->corners = corner_radii_all(0);
  blur->should_only_blur_bottom_layer = false;
  blur->transparency_mask_source = linked_node_init();
  blur->width = width;
  blur->height = height;

  scene_node_update(&blur->node, NULL);

  return blur;
}

void wlr_scene_blur_set_size(struct wlr_scene_blur* blur, int width, int height) {
  if (blur->width == width && blur->height == height) {
    return;
  }

  blur->width = width;
  blur->height = height;

  scene_node_update(&blur->node, NULL);
}

inline void wlr_scene_blur_set_corner_radius(struct wlr_scene_blur* blur, int corner_radius) {
  wlr_scene_blur_set_corner_radii(blur, corner_radii_all(corner_radius));
}

void wlr_scene_blur_set_corner_radii(struct wlr_scene_blur* blur, struct fx_corner_radii corners) {
  if (fx_corner_radii_eq(blur->corners, corners)) {
    return;
  }

  blur->corners = corners;
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_should_only_blur_bottom_layer(struct wlr_scene_blur* blur, bool should_only_blur_bottom_layer) {
  if (blur->should_only_blur_bottom_layer == should_only_blur_bottom_layer) {
    return;
  }

  blur->should_only_blur_bottom_layer = should_only_blur_bottom_layer;
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_transparency_mask_source(struct wlr_scene_blur* blur, struct wlr_scene_buffer* source) {
  if (source == NULL && blur->transparency_mask_source.link == NULL) {
    return;
  }

  if (source != NULL && linked_nodes_are_linked(&blur->transparency_mask_source, &source->blur)) {
    return;
  }

  linked_node_destroy(&blur->transparency_mask_source);
  linked_node_destroy(&source->blur);

  if (source != NULL) {
    linked_node_init_link(&blur->transparency_mask_source, &source->blur);
  }

  scene_node_update(&blur->node, NULL);
}

struct wlr_scene_buffer* wlr_scene_blur_get_transparency_mask_source(struct wlr_scene_blur* blur) {
  struct linked_node* node = linked_nodes_get_sibling(&blur->transparency_mask_source);
  if (node == NULL) {
    return NULL;
  }

  struct wlr_scene_buffer* output = wl_container_of(node, output, blur);
  return output;
}

void wlr_scene_blur_set_alpha(struct wlr_scene_blur* blur, float alpha) {
  if (blur->alpha == alpha) {
    return;
  }

  blur->alpha = alpha;
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_ignore_alpha(struct wlr_scene_blur* blur, float ignore_alpha) {
  if (blur->ignore_alpha == ignore_alpha) {
    return;
  }

  blur->ignore_alpha = ignore_alpha;
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_strength(struct wlr_scene_blur* blur, float strength) {
  if (blur->strength == strength) {
    return;
  }

  blur->strength = strength;
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_blur_set_clipped_region(struct wlr_scene_blur* blur, struct clipped_region clipped_region) {
  if (blur->clipped_region.inside == clipped_region.inside
      && fx_corner_radii_eq(blur->clipped_region.corners, clipped_region.corners)
      && wlr_box_equal(&blur->clipped_region.area, &clipped_region.area)) {
    return;
  }

  blur->clipped_region = clipped_region;
  scene_node_update(&blur->node, NULL);
}

void wlr_scene_set_background_color(struct wlr_scene* scene, const float color[static 4]) {
  if (memcmp(scene->background_color, color, sizeof(scene->background_color)) == 0) {
    return;
  }

  memcpy(scene->background_color, color, sizeof(scene->background_color));

  // The color decides both what the clear paints and which rects leave the
  // render list, so every output's whole surface is stale.
  struct wlr_scene_output* scene_output;
  wl_list_for_each(scene_output, &scene->outputs, link) { scene_output_damage_whole(scene_output); }
}

void wlr_scene_set_blur_data(
    struct wlr_scene* scene, int num_passes, int radius, float noise, float brightness, float contrast, float saturation
) {
  struct blur_data* buff_data = &scene->blur_data;
  if (buff_data->num_passes == num_passes
      && buff_data->radius == radius
      && buff_data->noise == noise
      && buff_data->brightness == brightness
      && buff_data->contrast == contrast
      && buff_data->saturation == saturation) {
    return;
  }

  buff_data->num_passes = num_passes;
  buff_data->radius = radius;
  buff_data->noise = noise;
  buff_data->brightness = brightness;
  buff_data->contrast = contrast;
  buff_data->saturation = saturation;

  mark_all_optimized_blur_nodes_dirty(&scene->tree.node);
  scene_node_update(&scene->tree.node, NULL);
}

void wlr_scene_set_blur_num_passes(struct wlr_scene* scene, int num_passes) {
  struct blur_data* buff_data = &scene->blur_data;
  if (buff_data->num_passes == num_passes) {
    return;
  }
  buff_data->num_passes = num_passes;
  mark_all_optimized_blur_nodes_dirty(&scene->tree.node);
  scene_node_update(&scene->tree.node, NULL);
}

void wlr_scene_set_blur_radius(struct wlr_scene* scene, int radius) {
  struct blur_data* buff_data = &scene->blur_data;
  if (buff_data->radius == radius) {
    return;
  }
  buff_data->radius = radius;
  mark_all_optimized_blur_nodes_dirty(&scene->tree.node);
  scene_node_update(&scene->tree.node, NULL);
}

void wlr_scene_set_blur_noise(struct wlr_scene* scene, float noise) {
  struct blur_data* buff_data = &scene->blur_data;
  if (buff_data->noise == noise) {
    return;
  }
  buff_data->noise = noise;
  mark_all_optimized_blur_nodes_dirty(&scene->tree.node);
  scene_node_update(&scene->tree.node, NULL);
}

void wlr_scene_set_blur_brightness(struct wlr_scene* scene, float brightness) {
  struct blur_data* buff_data = &scene->blur_data;
  if (buff_data->brightness == brightness) {
    return;
  }
  buff_data->brightness = brightness;
  mark_all_optimized_blur_nodes_dirty(&scene->tree.node);
  scene_node_update(&scene->tree.node, NULL);
}

void wlr_scene_set_blur_contrast(struct wlr_scene* scene, float contrast) {
  struct blur_data* buff_data = &scene->blur_data;
  if (buff_data->contrast == contrast) {
    return;
  }
  buff_data->contrast = contrast;
  mark_all_optimized_blur_nodes_dirty(&scene->tree.node);
  scene_node_update(&scene->tree.node, NULL);
}

void wlr_scene_set_blur_saturation(struct wlr_scene* scene, float saturation) {
  struct blur_data* buff_data = &scene->blur_data;
  if (buff_data->saturation == saturation) {
    return;
  }
  buff_data->saturation = saturation;
  mark_all_optimized_blur_nodes_dirty(&scene->tree.node);
  scene_node_update(&scene->tree.node, NULL);
}

struct wlr_scene_optimized_blur* wlr_scene_optimized_blur_create(struct wlr_scene_tree* parent, int width, int height) {
  struct wlr_scene_optimized_blur* scene_blur = calloc(1, sizeof(*scene_blur));
  if (scene_blur == NULL) {
    return NULL;
  }
  assert(parent);
  scene_node_init(&scene_blur->node, WLR_SCENE_NODE_OPTIMIZED_BLUR, parent);

  scene_blur->width = width;
  scene_blur->height = height;
  scene_blur->dirty = false;

  scene_node_update(&scene_blur->node, NULL);

  return scene_blur;
}

void wlr_scene_optimized_blur_set_size(struct wlr_scene_optimized_blur* blur_node, int width, int height) {
  assert(blur_node);
  if (blur_node->width == width && blur_node->height == height) {
    return;
  }

  blur_node->width = width;
  blur_node->height = height;

  wlr_scene_optimized_blur_mark_dirty(blur_node);
}

void wlr_scene_optimized_blur_mark_dirty(struct wlr_scene_optimized_blur* blur_node) {
  // Skip re-rendering the optimized blur if the blur node is disabled
  if (blur_node && !blur_node->node.enabled) {
    return;
  }

  blur_node->dirty = true;

  scene_node_update(&blur_node->node, NULL);
}

struct wlr_scene_buffer* wlr_scene_buffer_create(struct wlr_scene_tree* parent, struct wlr_buffer* buffer) {
  struct wlr_scene_buffer* scene_buffer = calloc(1, sizeof(*scene_buffer));
  if (scene_buffer == NULL) {
    return NULL;
  }
  assert(parent);
  scene_node_init(&scene_buffer->node, WLR_SCENE_NODE_BUFFER, parent);

  wl_signal_init(&scene_buffer->events.outputs_update);
  wl_signal_init(&scene_buffer->events.output_enter);
  wl_signal_init(&scene_buffer->events.output_leave);
  wl_signal_init(&scene_buffer->events.output_sample);
  wl_signal_init(&scene_buffer->events.frame_done);

  pixman_region32_init(&scene_buffer->opaque_region);
  wl_list_init(&scene_buffer->buffer_release.link);
  wl_list_init(&scene_buffer->renderer_destroy.link);
  scene_buffer->opacity = 1;
  scene_buffer->luminance_multiplier = 1.0f;

  scene_buffer->corners = corner_radii_none();

  scene_buffer->blur = linked_node_init();

  scene_buffer_set_buffer(scene_buffer, buffer);
  scene_node_update(&scene_buffer->node, NULL);

  return scene_buffer;
}

void wlr_scene_buffer_set_buffer_with_options(
    struct wlr_scene_buffer* scene_buffer, struct wlr_buffer* buffer,
    const struct wlr_scene_buffer_set_buffer_options* options
) {
  const struct wlr_scene_buffer_set_buffer_options default_options = {0};
  if (options == NULL) {
    options = &default_options;
  }

  // specifying a region for a NULL buffer doesn't make sense. We need to know
  // about the buffer to scale the buffer local coordinates down to scene
  // coordinates.
  assert(buffer || !options->damage);

  bool mapped = buffer != NULL;
  bool prev_mapped = scene_buffer->buffer != NULL || scene_buffer->texture != NULL;

  if (!mapped && !prev_mapped) {
    // unmapping already unmapped buffer - noop
    return;
  }

  // if this node used to not be mapped or its previous displayed
  // buffer region will be different from what the new buffer would
  // produce we need to update the node.
  bool update = mapped != prev_mapped;
  if (buffer != NULL && scene_buffer->dst_width == 0 && scene_buffer->dst_height == 0) {
    update = update || scene_buffer->buffer_width != buffer->width || scene_buffer->buffer_height != buffer->height;
  }

  // If this is a buffer change, check if it's a single pixel buffer.
  // Cache that so we can still apply rendering optimisations even when
  // the original buffer has been freed after texture upload.
  if (buffer != scene_buffer->buffer) {
    scene_buffer->is_single_pixel_buffer = false;
    struct wlr_client_buffer* client_buffer = NULL;
    if (buffer != NULL) {
      client_buffer = wlr_client_buffer_get(buffer);
    }
    if (client_buffer != NULL && client_buffer->source != NULL) {
      struct wlr_single_pixel_buffer_v1* single_pixel_buffer =
          wlr_single_pixel_buffer_v1_try_from_buffer(client_buffer->source);
      if (single_pixel_buffer != NULL) {
        scene_buffer->is_single_pixel_buffer = true;
        scene_buffer->single_pixel_buffer_color[0] = single_pixel_buffer->r;
        scene_buffer->single_pixel_buffer_color[1] = single_pixel_buffer->g;
        scene_buffer->single_pixel_buffer_color[2] = single_pixel_buffer->b;
        scene_buffer->single_pixel_buffer_color[3] = single_pixel_buffer->a;
      }
    }
  }

  scene_buffer_set_buffer(scene_buffer, buffer);
  scene_buffer_set_texture(scene_buffer, NULL);
  scene_buffer_set_wait_timeline(scene_buffer, options->wait_timeline, options->wait_point);

  if (update) {
    scene_node_update(&scene_buffer->node, NULL);
    // updating the node will already damage the whole node for us. Return
    // early to not damage again
    return;
  }

  int lx, ly;
  if (!wlr_scene_node_coords(&scene_buffer->node, &lx, &ly)) {
    return;
  }

  const struct scene_presentation presentation = scene_presentation_transform(&scene_buffer->node);
  if (presentation.active) {
    // Resampling can spread a buffer-local update across fractional edges.
    if (options->damage == NULL || pixman_region32_not_empty(options->damage)) {
      scene_node_note_update(&scene_buffer->node);
      scene_damage_outputs(scene_node_get_root(&scene_buffer->node), &scene_buffer->node.visible);
    }
    return;
  }

  pixman_region32_t fallback_damage;
  pixman_region32_init_rect(&fallback_damage, 0, 0, buffer->width, buffer->height);
  const pixman_region32_t* damage = options->damage;
  if (!damage) {
    damage = &fallback_damage;
  }

  struct wlr_fbox box = scene_buffer->src_box;
  if (wlr_fbox_empty(&box)) {
    box.x = 0;
    box.y = 0;
    box.width = buffer->width;
    box.height = buffer->height;
  }

  wlr_fbox_transform(&box, &box, scene_buffer->transform, buffer->width, buffer->height);

  float scale_x, scale_y;
  if (scene_buffer->dst_width || scene_buffer->dst_height) {
    scale_x = scene_buffer->dst_width / box.width;
    scale_y = scene_buffer->dst_height / box.height;
  } else {
    scale_x = buffer->width / box.width;
    scale_y = buffer->height / box.height;
  }

  pixman_region32_t trans_damage;
  pixman_region32_init(&trans_damage);
  wlr_region_transform(&trans_damage, damage, scene_buffer->transform, buffer->width, buffer->height);
  pixman_region32_intersect_rect(&trans_damage, &trans_damage, box.x, box.y, box.width, box.height);
  pixman_region32_translate(&trans_damage, -box.x, -box.y);

  // Background content can be covered by a window while its cached blur is
  // still visible through that window. Track damage before visibility culling.
  if (!pixman_region32_empty(&trans_damage)) {
    scene_node_note_update(&scene_buffer->node);
  }

  struct wlr_scene* scene = scene_node_get_root(&scene_buffer->node);
  struct wlr_scene_output* scene_output;
  wl_list_for_each(scene_output, &scene->outputs, link) {
    float output_scale = scene_output->output->scale;
    float output_scale_x = output_scale * scale_x;
    float output_scale_y = output_scale * scale_y;
    pixman_region32_t output_damage;
    pixman_region32_init(&output_damage);
    wlr_region_scale_xy(&output_damage, &trans_damage, output_scale_x, output_scale_y);

    // One output pixel will match (buffer_scale_x)x(buffer_scale_y) buffer pixels.
    // If the buffer is upscaled on the given axis (output_scale_* > 1.0,
    // buffer_scale_* < 1.0), its contents will bleed into adjacent
    // (ceil(output_scale_* / 2)) output pixels because of linear filtering.
    // Additionally, if the buffer is downscaled (output_scale_* < 1.0,
    // buffer_scale_* > 1.0), and one output pixel matches a non-integer number of
    // buffer pixels, its contents will bleed into neighboring output pixels.
    // Handle both cases by computing buffer_scale_{x,y} and checking if they are
    // integer numbers; ceilf() is used to ensure that the distance is at least 1.
    float buffer_scale_x = 1.0f / output_scale_x;
    float buffer_scale_y = 1.0f / output_scale_y;
    int dist_x = floor(buffer_scale_x) != buffer_scale_x ? (int)ceilf(output_scale_x / 2.0f) : 0;
    int dist_y = floor(buffer_scale_y) != buffer_scale_y ? (int)ceilf(output_scale_y / 2.0f) : 0;
    // TODO: expand with per-axis distances
    wlr_region_expand(&output_damage, &output_damage, dist_x >= dist_y ? dist_x : dist_y);

    pixman_region32_t cull_region;
    pixman_region32_init(&cull_region);
    pixman_region32_copy(&cull_region, &scene_buffer->node.visible);
    scale_region(&cull_region, output_scale, true);
    pixman_region32_translate(&cull_region, -lx * output_scale, -ly * output_scale);
    pixman_region32_intersect(&output_damage, &output_damage, &cull_region);
    pixman_region32_fini(&cull_region);

    pixman_region32_translate(
        &output_damage, (int)round((lx - scene_output->x) * output_scale),
        (int)round((ly - scene_output->y) * output_scale)
    );
    output_to_buffer_coords(&output_damage, scene_output->output);
    scene_output_damage(scene_output, &output_damage);
    pixman_region32_fini(&output_damage);
  }

  pixman_region32_fini(&trans_damage);
  pixman_region32_fini(&fallback_damage);
}

void wlr_scene_buffer_set_buffer_with_damage(
    struct wlr_scene_buffer* scene_buffer, struct wlr_buffer* buffer, const pixman_region32_t* damage
) {
  const struct wlr_scene_buffer_set_buffer_options options = {
      .damage = damage,
  };
  wlr_scene_buffer_set_buffer_with_options(scene_buffer, buffer, &options);
}

void wlr_scene_buffer_set_buffer(struct wlr_scene_buffer* scene_buffer, struct wlr_buffer* buffer) {
  wlr_scene_buffer_set_buffer_with_options(scene_buffer, buffer, NULL);
}

void wlr_scene_buffer_set_opaque_region(struct wlr_scene_buffer* scene_buffer, const pixman_region32_t* region) {
  if (pixman_region32_equal(&scene_buffer->opaque_region, region)) {
    return;
  }

  pixman_region32_copy(&scene_buffer->opaque_region, region);

  int x, y;
  if (!wlr_scene_node_coords(&scene_buffer->node, &x, &y)) {
    return;
  }

  pixman_region32_t update_region;
  pixman_region32_init(&update_region);
  scene_node_bounds(&scene_buffer->node, x, y, &update_region);
  scene_update_region(scene_node_get_root(&scene_buffer->node), &update_region);
  pixman_region32_fini(&update_region);
}

void wlr_scene_buffer_set_source_box(struct wlr_scene_buffer* scene_buffer, const struct wlr_fbox* box) {
  if (wlr_fbox_equal(&scene_buffer->src_box, box)) {
    return;
  }

  if (box != NULL) {
    assert(box->x >= 0 && box->y >= 0 && box->width >= 0 && box->height >= 0);
    scene_buffer->src_box = *box;
  } else {
    scene_buffer->src_box = (struct wlr_fbox){0};
  }

  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_dest_size(struct wlr_scene_buffer* scene_buffer, int width, int height) {
  if (scene_buffer->dst_width == width && scene_buffer->dst_height == height) {
    return;
  }

  assert(width >= 0 && height >= 0);
  scene_buffer->dst_width = width;
  scene_buffer->dst_height = height;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_transform(struct wlr_scene_buffer* scene_buffer, enum wl_output_transform transform) {
  if (scene_buffer->transform == transform) {
    return;
  }

  scene_buffer->transform = transform;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_send_frame_done(struct wlr_scene_buffer* scene_buffer, struct wlr_scene_frame_done_event* event) {
  if (!pixman_region32_empty(&scene_buffer->node.visible)
      || umbrielfx_scene_buffer_captured(scene_buffer, event->output)) {
    wl_signal_emit_mutable(&scene_buffer->events.frame_done, event);
  }
}

void wlr_scene_buffer_set_opacity(struct wlr_scene_buffer* scene_buffer, float opacity) {
  if (scene_buffer->opacity == opacity) {
    return;
  }

  assert(opacity >= 0 && opacity <= 1);
  scene_buffer->opacity = opacity;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_filter_mode(struct wlr_scene_buffer* scene_buffer, enum wlr_scale_filter_mode filter_mode) {
  if (scene_buffer->filter_mode == filter_mode) {
    return;
  }

  scene_buffer->filter_mode = filter_mode;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_continuous_sampling(struct wlr_scene_buffer* scene_buffer, bool enabled) {
  if (scene_buffer->continuous_sampling == enabled) {
    return;
  }
  scene_buffer->continuous_sampling = enabled;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_sampling_reference_size(struct wlr_scene_buffer* scene_buffer, int width, int height) {
  assert(width >= 0 && height >= 0);
  if (scene_buffer->sampling_reference_width == width && scene_buffer->sampling_reference_height == height) {
    return;
  }
  scene_buffer->sampling_reference_width = width;
  scene_buffer->sampling_reference_height = height;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_transfer_function(
    struct wlr_scene_buffer* scene_buffer, enum wlr_color_transfer_function transfer_function
) {
  if (scene_buffer->transfer_function == transfer_function) {
    return;
  }

  scene_buffer->transfer_function = transfer_function;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_transfer_function_power(struct wlr_scene_buffer* scene_buffer, float power) {
  if (!isfinite(power) || power < 0.0f) {
    power = 0.0f;
  }
  if (scene_buffer->transfer_function_power == power) {
    return;
  }

  scene_buffer->transfer_function_power = power;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_decode_transform(
    struct wlr_scene_buffer* scene_buffer, struct wlr_color_transform* transform
) {
  if (scene_buffer->decode_transform == transform) {
    return;
  }

  if (transform != NULL) {
    wlr_color_transform_ref(transform);
  }
  if (scene_buffer->decode_transform != NULL) {
    wlr_color_transform_unref(scene_buffer->decode_transform);
  }
  scene_buffer->decode_transform = transform;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_primaries(struct wlr_scene_buffer* scene_buffer, enum wlr_color_named_primaries primaries) {
  if (scene_buffer->primaries == primaries) {
    return;
  }

  scene_buffer->primaries = primaries;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_luminance_multiplier(struct wlr_scene_buffer* scene_buffer, float multiplier) {
  assert(isfinite(multiplier) && multiplier > 0.0f);
  if (scene_buffer->luminance_multiplier == multiplier) {
    return;
  }

  scene_buffer->luminance_multiplier = multiplier;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_custom_primaries(
    struct wlr_scene_buffer* scene_buffer, const struct wlr_color_primaries* primaries
) {
  bool enabled = primaries != NULL;
  if (scene_buffer->has_custom_primaries == enabled
      && (!enabled || memcmp(&scene_buffer->custom_primaries, primaries, sizeof(*primaries)) == 0)) {
    return;
  }
  scene_buffer->has_custom_primaries = enabled;
  scene_buffer->custom_primaries = enabled ? *primaries : (struct wlr_color_primaries){0};
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_luminances(
    struct wlr_scene_buffer* scene_buffer, const struct wlr_color_luminances* luminances, bool absolute
) {
  struct wlr_color_luminances value = luminances != NULL ? *luminances : (struct wlr_color_luminances){0};
  if (memcmp(&scene_buffer->luminances, &value, sizeof(value)) == 0 && scene_buffer->absolute_luminance == absolute) {
    return;
  }
  scene_buffer->luminances = value;
  scene_buffer->absolute_luminance = absolute;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_copy_color(struct wlr_scene_buffer* dst, const struct wlr_scene_buffer* src) {
  wlr_scene_buffer_set_transfer_function(dst, src->transfer_function);
  wlr_scene_buffer_set_transfer_function_power(dst, src->transfer_function_power);
  wlr_scene_buffer_set_decode_transform(dst, src->decode_transform);
  wlr_scene_buffer_set_primaries(dst, src->primaries);
  wlr_scene_buffer_set_custom_primaries(dst, src->has_custom_primaries ? &src->custom_primaries : NULL);
  wlr_scene_buffer_set_luminances(dst, &src->luminances, src->absolute_luminance);
  wlr_scene_buffer_set_luminance_multiplier(dst, src->luminance_multiplier);
  wlr_scene_buffer_set_color_encoding(dst, src->color_encoding);
  wlr_scene_buffer_set_color_range(dst, src->color_range);
}

void wlr_scene_buffer_set_color_encoding(
    struct wlr_scene_buffer* scene_buffer, enum wlr_color_encoding color_encoding
) {
  if (scene_buffer->color_encoding == color_encoding) {
    return;
  }

  scene_buffer->color_encoding = color_encoding;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_color_range(struct wlr_scene_buffer* scene_buffer, enum wlr_color_range color_range) {
  if (scene_buffer->color_range == color_range) {
    return;
  }

  scene_buffer->color_range = color_range;
  scene_node_update(&scene_buffer->node, NULL);
}

inline void wlr_scene_buffer_set_corner_radius(struct wlr_scene_buffer* scene_buffer, int radii) {
  wlr_scene_buffer_set_corner_radii(scene_buffer, corner_radii_all(radii));
}

void wlr_scene_buffer_set_corner_radii(struct wlr_scene_buffer* scene_buffer, struct fx_corner_radii corner_radii) {
  if (fx_corner_radii_eq(scene_buffer->corners, corner_radii)) {
    return;
  }

  scene_buffer->corners = corner_radii;
  scene_node_update(&scene_buffer->node, NULL);
}

void wlr_scene_buffer_set_corner_box(struct wlr_scene_buffer* scene_buffer, const struct wlr_box* box) {
  const struct wlr_box next = box != NULL ? *box : (struct wlr_box){0};
  if (wlr_box_equal(&scene_buffer->corner_box, &next)) {
    return;
  }

  scene_buffer->corner_box = next;
  scene_node_update(&scene_buffer->node, NULL);
}

static struct wlr_texture*
scene_buffer_get_texture(struct wlr_scene_buffer* scene_buffer, struct wlr_renderer* renderer) {
  if (scene_buffer->buffer == NULL || scene_buffer->texture != NULL) {
    return scene_buffer->texture;
  }

  struct wlr_client_buffer* client_buffer = wlr_client_buffer_get(scene_buffer->buffer);
  if (client_buffer != NULL) {
    return client_buffer->texture;
  }

  struct wlr_texture* texture = wlr_texture_from_buffer(renderer, scene_buffer->buffer);
  if (texture != NULL && scene_buffer->own_buffer) {
    scene_buffer->own_buffer = false;
    wlr_buffer_unlock(scene_buffer->buffer);
  }
  scene_buffer_set_texture(scene_buffer, texture);
  return texture;
}

void scene_node_get_size(struct wlr_scene_node* node, int* width, int* height) {
  *width = 0;
  *height = 0;

  switch (node->type) {
  case WLR_SCENE_NODE_TREE:
    return;
  case WLR_SCENE_NODE_RECT:;
    struct wlr_scene_rect* scene_rect = wlr_scene_rect_from_node(node);
    *width = scene_rect->width;
    *height = scene_rect->height;
    break;
  case WLR_SCENE_NODE_BORDER:;
    struct wlr_scene_border* scene_border = wlr_scene_border_from_node(node);
    *width = scene_border->width;
    *height = scene_border->height;
    break;
  case WLR_SCENE_NODE_BUFFER:;
    struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(node);
    if (scene_buffer->dst_width > 0 && scene_buffer->dst_height > 0) {
      *width = scene_buffer->dst_width;
      *height = scene_buffer->dst_height;
    } else {
      *width = scene_buffer->buffer_width;
      *height = scene_buffer->buffer_height;
      wlr_output_transform_coords(scene_buffer->transform, width, height);
    }
    break;
  case WLR_SCENE_NODE_SHADOW:;
    struct wlr_scene_shadow* scene_shadow = wlr_scene_shadow_from_node(node);
    *width = scene_shadow->width;
    *height = scene_shadow->height;
    break;
  case WLR_SCENE_NODE_OPTIMIZED_BLUR:;
    struct wlr_scene_optimized_blur* scene_blur = wlr_scene_optimized_blur_from_node(node);
    *width = scene_blur->width;
    *height = scene_blur->height;
    break;
  case WLR_SCENE_NODE_BLUR:;
    struct wlr_scene_blur* blur = wlr_scene_blur_from_node(node);
    *width = blur->width;
    *height = blur->height;
    break;
  }
}

void wlr_scene_node_set_enabled(struct wlr_scene_node* node, bool enabled) {
  if (node->enabled == enabled) {
    return;
  }

  int x, y;
  pixman_region32_t visible;
  pixman_region32_init(&visible);
  if (wlr_scene_node_coords(node, &x, &y)) {
    scene_node_visibility(node, &visible);
  }

  node->enabled = enabled;

  scene_node_update(node, &visible);
}

void wlr_scene_node_set_position(struct wlr_scene_node* node, int x, int y) {
  if (node->x == x && node->y == y) {
    return;
  }

  node->x = x;
  node->y = y;
  scene_node_update(node, NULL);
}

bool wlr_scene_node_set_fractional_transform(
    struct wlr_scene_node* node, double x, double y, double scale_x, double scale_y
) {
  assert(isfinite(x) && isfinite(y) && isfinite(scale_x) && isfinite(scale_y));
  assert(scale_x > 0 && scale_y > 0);
  struct scene_fractional_transform* transform = scene_fractional_transform_get(node);
  if (x == 0 && y == 0 && scale_x == 1 && scale_y == 1) {
    if (transform != NULL) {
      scene_fractional_transform_destroy(&transform->addon);
      scene_node_update(node, NULL);
    }
    return true;
  }
  if (transform != NULL
      && transform->x == x
      && transform->y == y
      && transform->scale_x == scale_x
      && transform->scale_y == scale_y) {
    return true;
  }
  if (transform == NULL) {
    transform = calloc(1, sizeof(*transform));
    if (transform == NULL) {
      return false;
    }
    wlr_addon_init(
        &transform->addon, &node->addons, &scene_fractional_transform_impl, &scene_fractional_transform_impl
    );
  }
  transform->x = x;
  transform->y = y;
  transform->scale_x = scale_x;
  transform->scale_y = scale_y;
  scene_node_update(node, NULL);
  return true;
}

bool wlr_scene_node_copy_fractional_transform_for_snapshot(struct wlr_scene_node* node, struct wlr_scene_node* source) {
  const struct scene_presentation source_map = scene_presentation_transform(source);
  const struct scene_presentation parent_map = node->parent != NULL
      ? scene_presentation_transform(&node->parent->node)
      : (struct scene_presentation){.scale_x = 1, .scale_y = 1};
  int sx, sy, dx, dy;
  wlr_scene_node_coords(source, &sx, &sy);
  wlr_scene_node_coords(node, &dx, &dy);
  return wlr_scene_node_set_fractional_transform(
      node, (sx * source_map.scale_x + source_map.x - parent_map.x) / parent_map.scale_x - dx,
      (sy * source_map.scale_y + source_map.y - parent_map.y) / parent_map.scale_y - dy,
      source_map.scale_x / parent_map.scale_x, source_map.scale_y / parent_map.scale_y
  );
}

void wlr_scene_node_place_above(struct wlr_scene_node* node, struct wlr_scene_node* sibling) {
  assert(node != sibling);
  assert(node->parent == sibling->parent);

  if (node->link.prev == &sibling->link) {
    return;
  }

  wl_list_remove(&node->link);
  wl_list_insert(&sibling->link, &node->link);
  scene_node_update(node, NULL);
}

void wlr_scene_node_place_below(struct wlr_scene_node* node, struct wlr_scene_node* sibling) {
  assert(node != sibling);
  assert(node->parent == sibling->parent);

  if (node->link.next == &sibling->link) {
    return;
  }

  wl_list_remove(&node->link);
  wl_list_insert(sibling->link.prev, &node->link);
  scene_node_update(node, NULL);
}

void wlr_scene_node_raise_to_top(struct wlr_scene_node* node) {
  struct wlr_scene_node* current_top = wl_container_of(node->parent->children.prev, current_top, link);
  if (node == current_top) {
    return;
  }
  wlr_scene_node_place_above(node, current_top);
}

void wlr_scene_node_lower_to_bottom(struct wlr_scene_node* node) {
  struct wlr_scene_node* current_bottom = wl_container_of(node->parent->children.next, current_bottom, link);
  if (node == current_bottom) {
    return;
  }
  wlr_scene_node_place_below(node, current_bottom);
}

void wlr_scene_node_reparent(struct wlr_scene_node* node, struct wlr_scene_tree* new_parent) {
  assert(new_parent != NULL);

  if (node->parent == new_parent) {
    return;
  }

  /* Ensure that a node cannot become its own ancestor */
  for (struct wlr_scene_tree* ancestor = new_parent; ancestor != NULL; ancestor = ancestor->node.parent) {
    assert(&ancestor->node != node);
  }

  int x, y;
  pixman_region32_t visible;
  pixman_region32_init(&visible);
  if (wlr_scene_node_coords(node, &x, &y)) {
    scene_node_visibility(node, &visible);
  }

  // The usual update runs after reparenting, so notify the old ancestry while
  // the node still belongs to it. Both cached backgrounds may have changed.
  scene_node_note_update(node);
  capture_policy_reparent(node, scene_node_get_root(node), scene_node_get_root(&new_parent->node));
  wl_list_remove(&node->link);
  node->parent = new_parent;
  wl_list_insert(new_parent->children.prev, &node->link);
  scene_node_update(node, &visible);
  scene_node_update_surface_opacity(node);
}

bool wlr_scene_node_coords(struct wlr_scene_node* node, int* lx_ptr, int* ly_ptr) {
  assert(node);

  int lx = 0, ly = 0;
  bool enabled = true;
  while (true) {
    lx += node->x;
    ly += node->y;
    enabled = enabled && node->enabled;
    if (node->parent == NULL) {
      break;
    }

    node = &node->parent->node;
  }

  *lx_ptr = lx;
  *ly_ptr = ly;
  return enabled;
}

// A sibling backdrop stays outside the owner's transforms and captures.
struct scene_dim {
  struct wlr_addon owner_addon;
  struct wlr_addon rect_addon;
  struct wl_listener parent_destroy;
  struct wlr_scene_tree* parent;
  struct wlr_scene_rect* rect;
};

static void scene_dim_rect_destroy(struct wlr_addon* addon) {
  struct scene_dim* dim = wl_container_of(addon, dim, rect_addon);
  dim->rect = NULL;
  wlr_addon_finish(addon);
}

static const struct wlr_addon_interface scene_dim_rect_impl = {
    .name = "scene_dim_rect",
    .destroy = scene_dim_rect_destroy,
};

static void scene_dim_destroy(struct wlr_addon* addon) {
  struct scene_dim* dim = wl_container_of(addon, dim, owner_addon);
  wlr_addon_finish(addon);
  wl_list_remove(&dim->parent_destroy.link);
  if (dim->rect != NULL) {
    wlr_scene_node_destroy(&dim->rect->node);
  }
  free(dim);
}

static const struct wlr_addon_interface scene_dim_impl = {
    .name = "scene_dim",
    .destroy = scene_dim_destroy,
};

static void scene_dim_parent_destroy(struct wl_listener* listener, void* data) {
  struct scene_dim* dim = wl_container_of(listener, dim, parent_destroy);
  wl_list_remove(&dim->parent_destroy.link);
  wl_list_init(&dim->parent_destroy.link);
  dim->parent = NULL;
  // Remove the sibling before the parent's child walk caches its next pointer.
  if (dim->rect != NULL) {
    wlr_scene_node_destroy(&dim->rect->node);
  }
}

static bool
scene_dim_visible_iterator(struct wlr_scene_node* node, int lx, int ly, const pixman_region32_t* clip, void* data) {
  // Only surface buffers determine whether the owner reaches this output.
  if (node->type != WLR_SCENE_NODE_BUFFER) {
    return false;
  }
  struct wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(node);
  if (buffer->buffer == NULL || buffer->opacity <= 0.0F) {
    return false;
  }
  const struct wlr_box* box = data;
  struct wlr_box bounds = {.x = lx, .y = ly};
  scene_node_get_size(node, &bounds.width, &bounds.height);
  scene_presentation_bounds(node, &bounds);
  if (!wlr_box_intersection(&bounds, &bounds, box)) {
    return false;
  }
  return clip == NULL
      || pixman_region32_contains_rectangle(
             clip, &(pixman_box32_t){bounds.x, bounds.y, bounds.x + bounds.width, bounds.y + bounds.height}
         )
      != PIXMAN_REGION_OUT;
}

bool wlr_scene_node_set_dim_behind(struct wlr_scene_node* node, const struct wlr_box* box, float alpha) {
  assert(isfinite(alpha) && alpha >= 0.0F && alpha <= 1.0F);
  struct wlr_addon* addon = wlr_addon_find(&node->addons, &scene_dim_impl, &scene_dim_impl);
  struct scene_dim* dim = addon != NULL ? wl_container_of(addon, dim, owner_addon) : NULL;
  if (box == NULL || wlr_box_empty(box) || alpha == 0.0F || node->parent == NULL) {
    if (dim != NULL && dim->rect != NULL) {
      wlr_scene_node_set_enabled(&dim->rect->node, false);
    }
    return true;
  }
  if (dim == NULL) {
    dim = calloc(1, sizeof(*dim));
    if (dim == NULL) {
      return false;
    }
    wl_list_init(&dim->parent_destroy.link);
    dim->parent_destroy.notify = scene_dim_parent_destroy;
    wlr_addon_init(&dim->owner_addon, &node->addons, &scene_dim_impl, &scene_dim_impl);
  }
  if (dim->parent != node->parent) {
    wl_list_remove(&dim->parent_destroy.link);
    dim->parent = node->parent;
    wl_signal_add(&dim->parent->node.events.destroy, &dim->parent_destroy);
  }
  if (dim->rect == NULL) {
    const float black[4] = {0.0F, 0.0F, 0.0F, 0.0F};
    dim->rect = wlr_scene_rect_create(node->parent, 0, 0, black);
    if (dim->rect == NULL) {
      return false;
    }
    wlr_addon_init(&dim->rect_addon, &dim->rect->node.addons, &scene_dim_rect_impl, &scene_dim_rect_impl);
  }
  struct wlr_scene_node* backdrop = &dim->rect->node;
  if (!umbrielfx_scene_node_share_capture_policy(backdrop, node)) {
    return false;
  }
  wlr_scene_node_reparent(backdrop, node->parent);
  wlr_scene_node_place_below(backdrop, node);
  int x, y;
  const bool enabled = wlr_scene_node_coords(node, &x, &y);
  struct wlr_box search = *box;
  const bool covered = enabled && scene_nodes_in_box(node, &search, scene_dim_visible_iterator, &search);
  wlr_scene_node_set_position(backdrop, box->x - x + node->x, box->y - y + node->y);
  wlr_scene_rect_set_size(dim->rect, box->width, box->height);
  const float black[4] = {0.0F, 0.0F, 0.0F, alpha};
  wlr_scene_rect_set_color(dim->rect, black);
  wlr_scene_node_set_enabled(backdrop, covered);
  return true;
}

static void scene_node_for_each_scene_buffer(
    struct wlr_scene_node* node, int lx, int ly, wlr_scene_buffer_iterator_func_t user_iterator, void* user_data
) {
  if (!node->enabled) {
    return;
  }

  lx += node->x;
  ly += node->y;

  if (node->type == WLR_SCENE_NODE_BUFFER) {
    struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(node);
    user_iterator(scene_buffer, lx, ly, user_data);
  } else if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_tree* scene_tree = wlr_scene_tree_from_node(node);
    struct wlr_scene_node* child;
    wl_list_for_each(child, &scene_tree->children, link) {
      scene_node_for_each_scene_buffer(child, lx, ly, user_iterator, user_data);
    }
  }
}

void wlr_scene_node_for_each_buffer(
    struct wlr_scene_node* node, wlr_scene_buffer_iterator_func_t user_iterator, void* user_data
) {
  scene_node_for_each_scene_buffer(node, 0, 0, user_iterator, user_data);
}

struct node_at_data {
  const struct wlr_scene_node* excluded;
  double lx, ly;
  double rx, ry;
  struct wlr_scene_node* node;
};

static bool
scene_node_at_iterator(struct wlr_scene_node* node, int lx, int ly, const pixman_region32_t* acc_clip, void* data) {
  struct node_at_data* at_data = data;
  if (wlr_addon_find(&node->addons, &scene_dim_rect_impl, &scene_dim_rect_impl) != NULL) {
    return false;
  }

  if (at_data->excluded != NULL) {
    for (const struct wlr_scene_node* parent = node; parent != NULL;
         parent = parent->parent ? &parent->parent->node : NULL) {
      if (parent == at_data->excluded) {
        return false;
      }
    }
  }

  if (acc_clip != NULL && !pixman_region32_contains_point(acc_clip, floor(at_data->lx), floor(at_data->ly), NULL)) {
    // Clipped away: the point falls through to whatever is below.
    return false;
  }

  const struct scene_presentation map = scene_presentation_transform(node);
  double rx = (at_data->lx - map.x) / map.scale_x - lx;
  double ry = (at_data->ly - map.y) / map.scale_y - ly;
  int width, height;
  scene_node_get_size(node, &width, &height);
  if (rx < 0 || ry < 0 || rx >= width || ry >= height) {
    return false;
  }
  if (map.active) {
    int cx = lx, cy = ly;
    for (struct wlr_scene_node* ancestor = node; ancestor != NULL;
         ancestor = ancestor->parent != NULL ? &ancestor->parent->node : NULL) {
      pixman_region32_t clip;
      pixman_region32_init(&clip);
      const struct scene_presentation ancestor_map = scene_presentation_transform(ancestor);
      const bool outside = scene_node_logical_clip(ancestor, cx, cy, &clip)
          && !pixman_region32_contains_point(
                               &clip, floor((at_data->lx - ancestor_map.x) / ancestor_map.scale_x),
                               floor((at_data->ly - ancestor_map.y) / ancestor_map.scale_y), NULL
          );
      pixman_region32_fini(&clip);
      if (outside) {
        return false;
      }
      cx -= ancestor->x;
      cy -= ancestor->y;
    }
  }

  if (node->type == WLR_SCENE_NODE_BUFFER) {
    struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(node);

    if (scene_buffer->point_accepts_input && !scene_buffer->point_accepts_input(scene_buffer, &rx, &ry)) {
      return false;
    }
  } else if (node->type == WLR_SCENE_NODE_RECT) {
    struct wlr_scene_rect* rect = wlr_scene_rect_from_node(node);
    if (!rect->accepts_input) {
      return false;
    } else if (
        !wlr_box_empty(&rect->clipped_region.area)
        && wlr_box_contains_point(&rect->clipped_region.area, rx, ry) != rect->clipped_region.inside
    ) {
      // The retained side of the clip also owns input.
      return false;
    }
  } else if (
      node->type == WLR_SCENE_NODE_BORDER
      || node->type == WLR_SCENE_NODE_SHADOW
      || node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR
      || node->type == WLR_SCENE_NODE_BLUR
  ) {
    // Disable interaction
    return false;
  }

  at_data->rx = rx;
  at_data->ry = ry;
  at_data->node = node;
  return true;
}

struct wlr_scene_node* wlr_scene_node_at(struct wlr_scene_node* node, double lx, double ly, double* nx, double* ny) {
  return wlr_scene_node_at_excluding(node, lx, ly, nx, ny, NULL);
}

struct wlr_scene_node* wlr_scene_node_at_excluding(
    struct wlr_scene_node* node, double lx, double ly, double* nx, double* ny, const struct wlr_scene_node* excluded
) {
  struct wlr_box box = {.x = floor(lx), .y = floor(ly), .width = 1, .height = 1};

  struct node_at_data data = {.excluded = excluded, .lx = lx, .ly = ly};

  if (scene_nodes_in_box(node, &box, scene_node_at_iterator, &data)) {
    if (nx) {
      *nx = data.rx;
    }
    if (ny) {
      *ny = data.ry;
    }
    return data.node;
  }

  return NULL;
}

struct render_list_entry {
  struct wlr_scene_node* node;
  bool highlight_transparent_region;
  int x, y;
  // Separate capture visibility; NULL uses the display's cached region.
  pixman_region32_t* capture_visible;
};

static float
get_luminance_multiplier(const struct wlr_color_luminances* src_lum, const struct wlr_color_luminances* dst_lum) {
  return (dst_lum->reference / src_lum->reference) * (src_lum->max / dst_lum->max);
}

static const void* workspace_group(struct wlr_scene_node* node) {
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    struct scene_animation* animation = scene_animation_get(node);
    if (animation != NULL && animation->isolation_group != NULL) {
      return animation->isolation_group;
    }
  }
  return NULL;
}

static bool workspace_repeated(struct wlr_scene_node* node, const struct render_data* data) {
  return data->workspace_second && (data->workspace_same || workspace_group(node) == NULL);
}

static bool excluded_from_backdrop(struct wlr_scene_node* node, const void* group) {
  if (group == NULL) {
    return false;
  }
  const void* owner = workspace_group(node);
  return owner != NULL && owner != group;
}

static bool
scene_blur_node_effective(struct wlr_scene* scene, const struct wlr_scene_blur* blur, struct blur_data* effective) {
  if (blur->alpha <= 0.0f || blur->strength <= 0.0f) {
    return false;
  }
  struct blur_data data =
      blur->strength < 1.0f ? blur_data_apply_strength(&scene->blur_data, blur->strength) : scene->blur_data;
  if (!is_scene_blur_enabled(&data)) {
    return false;
  }
  if (effective != NULL) {
    *effective = data;
  }
  return true;
}
struct blur_mask_collector {
  const struct render_data* data;
  const pixman_region32_t* render_region;
  int origin_x;
  int origin_y;
  struct wlr_surface* root_surface;
  struct fx_render_texture_options* items;
  size_t count;
  size_t cap;
  struct wlr_box* clip_boxes;
  float* opacities;
};

static void collect_blur_mask_buffer(struct wlr_scene_buffer* buffer, int sx, int sy, void* user_data) {
  struct blur_mask_collector* col = user_data;
  if (col->root_surface != NULL) {
    struct wlr_scene_surface* scene_surface = wlr_scene_surface_try_from_buffer(buffer);
    if (scene_surface == NULL || wlr_surface_get_root_surface(scene_surface->surface) != col->root_surface) {
      return;
    }
  }
  struct wlr_texture* tex = scene_buffer_get_texture(buffer, col->data->output->output->renderer);
  if (tex == NULL) {
    return;
  }
  if (col->count == col->cap) {
    size_t new_cap = col->cap == 0 ? 4 : col->cap * 2;
    struct fx_render_texture_options* new_items = realloc(col->items, new_cap * sizeof(*new_items));
    struct wlr_box* new_boxes = realloc(col->clip_boxes, new_cap * sizeof(*new_boxes));
    float* new_opacities = realloc(col->opacities, new_cap * sizeof(*new_opacities));
    if (new_items == NULL || new_boxes == NULL || new_opacities == NULL) {
      free(new_items != NULL ? new_items : col->items);
      free(new_boxes != NULL ? new_boxes : col->clip_boxes);
      free(new_opacities != NULL ? new_opacities : col->opacities);
      col->items = NULL;
      col->clip_boxes = NULL;
      col->opacities = NULL;
      col->count = 0;
      col->cap = 0;
      return;
    }
    col->items = new_items;
    col->clip_boxes = new_boxes;
    col->opacities = new_opacities;
    col->cap = new_cap;
  }
  struct wlr_box buf_dst = {
      .x = col->origin_x + sx - col->data->logical.x,
      .y = col->origin_y + sy - col->data->logical.y,
  };
  scene_node_get_size(&buffer->node, &buf_dst.width, &buf_dst.height);
  transform_node_box(&buf_dst, col->data, &buffer->node);
  enum wl_output_transform buf_transform = wlr_output_transform_invert(buffer->transform);
  buf_transform = wlr_output_transform_compose(buf_transform, col->data->transform);
  const size_t idx = col->count++;
  col->clip_boxes[idx] = buf_dst;
  col->opacities[idx] = buffer->opacity;
  col->items[idx] = (struct fx_render_texture_options){
      .base =
          (struct wlr_render_texture_options){
              .texture = tex,
              .src_box = buffer->src_box,
              .dst_box = buf_dst,
              .transform = buf_transform,
              .clip = col->render_region,
              .alpha = &col->opacities[idx],
              .filter_mode = WLR_SCALE_FILTER_BILINEAR,
              .blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
          },
      .clip_box = &col->clip_boxes[idx],
      .corners = {0},
      .discard_transparent = false,
  };
}

static void scene_entry_render(struct render_list_entry* entry, const struct render_data* data) {
  struct wlr_scene_node* node = entry->node;
  // Backdrop effects are not part of a window's shadow caster. Shadows are
  // also excluded, preventing a shadow from recursively casting another one.
  if (data->shadow_capture
      && (node->type == WLR_SCENE_NODE_SHADOW
          || node->type == WLR_SCENE_NODE_BLUR
          || node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR)) {
    return;
  }
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(data->render_pass);

  pixman_region32_t render_region;
  pixman_region32_init(&render_region);
  pixman_region32_copy(&render_region, entry->capture_visible != NULL ? entry->capture_visible : &node->visible);
  pixman_region32_translate(&render_region, -data->logical.x, -data->logical.y);
  logical_to_buffer_coords(&render_region, data, true);
  const struct scene_presentation presentation = scene_presentation_transform(node);
  if (presentation.active) {
    scene_presentation_clip(node, data, &render_region);
  }
  pixman_region32_intersect(&render_region, &render_region, &data->damage);
  if (pixman_region32_empty(&render_region)) {
    pixman_region32_fini(&render_region);
    return;
  }

  int x = entry->x - data->logical.x;
  int y = entry->y - data->logical.y;

  struct wlr_box dst_box = {
      .x = x,
      .y = y,
  };
  scene_node_get_size(node, &dst_box.width, &dst_box.height);
  const struct wlr_box logical_dst_box = dst_box;
  transform_node_box(&dst_box, data, node);

  pixman_region32_t opaque;
  pixman_region32_init(&opaque);
  scene_node_opaque_region(data->effects, node, x, y, &opaque);
  logical_to_buffer_coords(&opaque, data, false);
  pixman_region32_subtract(&opaque, &render_region, &opaque);

  enum wl_output_transform node_transform = wlr_output_transform_compose(WL_OUTPUT_TRANSFORM_NORMAL, data->transform);

  struct wlr_scene* scene = data->output->scene;
  struct scene_light* light =
      node->type == WLR_SCENE_NODE_RECT && data->effects != NULL && data->effects->light_layer != NULL
      ? scene_light_from_node(node)
      : NULL;
  switch (node->type) {
  case WLR_SCENE_NODE_TREE:
    assert(false);
    break;
  case WLR_SCENE_NODE_RECT:;
    if (light != NULL) {
      if (light->source != NULL && light->source->shaders[FX_SLOT_BORDER_EFFECT] != NULL) {
        fx_render_pass_add_effect_light(
            fx_pass, data->capture_exclusion && data->effect_capture ? light->capture_cache : light->cache,
            &light->source->parameters[FX_SLOT_BORDER_EFFECT].light, &dst_box, &render_region
        );
      }
      break;
    }
    struct wlr_scene_rect* scene_rect = wlr_scene_rect_from_node(node);
    struct fx_corner_radii rect_corners = scene_rect->corners;

    fx_corner_radii_transform(node_transform, &rect_corners);

    struct wlr_box rect_clipped_region_box = scene_rect->clipped_region.area;
    struct fx_corner_radii rect_clipped_corners = scene_rect->clipped_region.corners;

    // Node relative -> Root relative
    rect_clipped_region_box.x += x;
    rect_clipped_region_box.y += y;

    transform_node_box(&rect_clipped_region_box, data, node);
    fx_corner_radii_transform(node_transform, &rect_clipped_corners);

    struct fx_render_rect_options rect_options = {
        .base =
            {
                .box = dst_box,
                .color =
                    {
                        .r = scene_rect->color[0],
                        .g = scene_rect->color[1],
                        .b = scene_rect->color[2],
                        .a = scene_rect->color[3],
                    },
                .clip = &render_region,
            },
        .clipped_region = {
            .area = rect_clipped_region_box,
            .corners = fx_corner_radii_scale(rect_clipped_corners, data->scale),
            .inside = scene_rect->clipped_region.inside,
        },
    };

    // TODO: Use the base wlr_render_pass_add_rect as a fast-path in the future
    if (!fx_corner_radii_is_empty(&rect_corners)) {
      struct fx_render_rounded_rect_options rounded_rect_options = {
          .base = rect_options.base,
          .corners = fx_corner_radii_scale(rect_corners, data->scale),
          .clipped_region = rect_options.clipped_region,
      };
      fx_render_pass_add_rounded_rect(fx_pass, &rounded_rect_options);
    } else {
      fx_render_pass_add_rect(fx_pass, &rect_options);
    }
    break;
  case WLR_SCENE_NODE_BORDER:;
    struct wlr_scene_border* scene_border = wlr_scene_border_from_node(node);
    struct wlr_box border_clipped_region_box = scene_border->clipped_region.area;
    struct fx_corner_radii border_clipped_corners = scene_border->clipped_region.corners;
    struct fx_corner_radii border_seam_corners = scene_border->seam_corners;
    struct fx_corner_radii border_outer_corners = scene_border->outer_corners;

    border_clipped_region_box.x += x;
    border_clipped_region_box.y += y;
    transform_node_box(&border_clipped_region_box, data, node);
    fx_corner_radii_transform(node_transform, &border_clipped_corners);
    fx_corner_radii_transform(node_transform, &border_seam_corners);
    fx_corner_radii_transform(node_transform, &border_outer_corners);

    fx_render_pass_add_border(
        fx_pass,
        &(struct fx_render_border_options){
            .box = dst_box,
            .clip = &render_region,
            .clipped_region =
                {
                    .area = border_clipped_region_box,
                    .corners = fx_corner_radii_scale(border_clipped_corners, data->scale),
                },
            .seam_corners = fx_corner_radii_scale(border_seam_corners, data->scale),
            .outer_corners = fx_corner_radii_scale(border_outer_corners, data->scale),
            .inner_width = scene_border->inner_width * data->scale,
            .outer_width = scene_border->outer_width * data->scale,
            .inner_color =
                {
                    .r = scene_border->inner_color[0],
                    .g = scene_border->inner_color[1],
                    .b = scene_border->inner_color[2],
                    .a = scene_border->inner_color[3],
                },
            .outer_color = {
                .r = scene_border->outer_color[0],
                .g = scene_border->outer_color[1],
                .b = scene_border->outer_color[2],
                .a = scene_border->outer_color[3],
            },
        }
    );
    break;
  case WLR_SCENE_NODE_BUFFER:;
    struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(node);
    struct fx_corner_radii buffer_corners = scene_buffer->corners;

    if (scene_buffer->is_single_pixel_buffer
        && scene_buffer->transfer_function == 0
        && !scene_buffer->has_custom_primaries
        && scene_buffer->luminances.reference == 0.0f
        && scene_buffer->luminance_multiplier == 1.0f
        && !scene_buffer->absolute_luminance) {
      // TODO: Render blur/rounded corners/etc here:

      // Render the buffer as a rect, this is likely to be more efficient
      wlr_render_pass_add_rect(
          data->render_pass,
          &(struct wlr_render_rect_options){
              .box = dst_box,
              .color =
                  {
                      .r = (float)scene_buffer->single_pixel_buffer_color[0] / (float)UINT32_MAX,
                      .g = (float)scene_buffer->single_pixel_buffer_color[1] / (float)UINT32_MAX,
                      .b = (float)scene_buffer->single_pixel_buffer_color[2] / (float)UINT32_MAX,
                      .a =
                          (float)scene_buffer->single_pixel_buffer_color[3] / (float)UINT32_MAX * scene_buffer->opacity,
                  },
              .clip = &render_region,
          }
      );
      break;
    }

    struct wlr_texture* texture = scene_buffer_get_texture(scene_buffer, data->output->output->renderer);
    if (texture == NULL) {
      fx_pass->animation_failed = true;
      scene_output_damage(data->output, &render_region);
      break;
    }

    enum wl_output_transform transform = wlr_output_transform_invert(scene_buffer->transform);
    transform = wlr_output_transform_compose(transform, data->transform);

    // A corner box lives in scene coordinates, so its radii follow the
    // output transform alone. Radii on the buffer's own quad follow the
    // buffer transform too.
    struct wlr_box corner_box = scene_buffer->corner_box;
    const bool has_corner_box = !wlr_box_empty(&corner_box);
    if (has_corner_box) {
      // Node relative -> Root relative
      corner_box.x += x;
      corner_box.y += y;
      transform_node_box(&corner_box, data, node);
      fx_corner_radii_transform(node_transform, &buffer_corners);
    } else {
      fx_corner_radii_transform(transform, &buffer_corners);
    }

    // Scene buffers use zero for unset colorimetry. Resolve that implicit
    // sRGB state before calling the strict named-primaries converter.
    enum wlr_color_named_primaries named_primaries = scene_buffer->primaries;
    if (named_primaries == 0) {
      named_primaries = WLR_COLOR_NAMED_PRIMARIES_SRGB;
    }
    struct wlr_color_primaries primaries;
    if (scene_buffer->has_custom_primaries) {
      primaries = scene_buffer->custom_primaries;
    } else {
      wlr_color_primaries_from_named(&primaries, named_primaries);
    }

    struct wlr_color_luminances src_lum, srgb_lum;
    enum wlr_color_transfer_function source_tf = scene_buffer->transfer_function;
    if (source_tf == 0) {
      source_tf = WLR_COLOR_TRANSFER_FUNCTION_SRGB;
    }
    wlr_color_transfer_function_get_default_luminance(source_tf, &src_lum);
    if (scene_buffer->luminances.reference > 0.0f) {
      src_lum = scene_buffer->luminances;
    }
    if (scene_buffer->luminances.reference == 0.0f
        && scene_buffer->transfer_function == WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ
        && data->output->sdr_white_level > 0.0f) {
      src_lum.reference = data->output->sdr_white_level;
    }
    wlr_color_transfer_function_get_default_luminance(WLR_COLOR_TRANSFER_FUNCTION_SRGB, &srgb_lum);
    // Custom descriptions anchor their black at blend zero and reference white
    // at blend one. Keep the established default conversion for named content.
    float luminance_multiplier = scene_buffer->luminances.reference > 0.0f
        ? (src_lum.max - src_lum.min) / (src_lum.reference - src_lum.min)
        : get_luminance_multiplier(&src_lum, &srgb_lum);
    luminance_multiplier *= scene_buffer->luminance_multiplier;
    if (scene_buffer->absolute_luminance && data->hdr && data->output->sdr_white_level > 0.0f) {
      struct wlr_color_luminances pq_lum;
      wlr_color_transfer_function_get_default_luminance(WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ, &pq_lum);
      luminance_multiplier *= pq_lum.reference / data->output->sdr_white_level;
    }

    // A destination extent is derived from logical edges, so it can differ
    // from the source extent by a fraction of a texel (a clip to XDG
    // geometry under fractional scale) or by one whole texel (a client that
    // renders at the exact output scale through wp_fractional_scale_v1).
    // Either one makes every fragment sample between two texels through
    // GL_LINEAR, which blurs subpixel-hinted text across the whole surface.
    // Snap the source box to integer texels, then adopt the destination
    // extent when it is within one texel, so sampling is exactly 1:1.
    //
    // The destination box itself is never resized to the buffer: it is the
    // compositor's layout geometry, and shrinking it uncovers a row of
    // pixels that no other node paints, such as the content hole punched
    // through a border.
    struct wlr_fbox src_box = scene_buffer->src_box;
    if (wlr_fbox_empty(&src_box)) {
      src_box.width = texture->width;
      src_box.height = texture->height;
    }
    const double src_x2 = src_box.x + src_box.width;
    const double src_y2 = src_box.y + src_box.height;

    // Whole texels the source region owns. Snapping outward would pull in a
    // texel the client painted for something else, which for a
    // client-side-decorated window is its transparent shadow margin: exactly
    // the line of background this avoids.
    struct wlr_fbox sample_box = {
        .x = ceil(src_box.x),
        .y = ceil(src_box.y),
        .width = floor(src_x2) - ceil(src_box.x),
        .height = floor(src_y2) - ceil(src_box.y),
    };
    if (sample_box.width < 1.0 || sample_box.height < 1.0) {
      sample_box = (struct wlr_fbox){0};
    }

    struct wlr_fbox snapped_src_box = {
        .x = round(src_box.x),
        .y = round(src_box.y),
        .width = round(src_x2) - round(src_box.x),
        .height = round(src_y2) - round(src_box.y),
    };

    // Destination extents in buffer axes: a rotated output swaps them.
    int src_dst_width = dst_box.width;
    int src_dst_height = dst_box.height;
    wlr_output_transform_coords(transform, &src_dst_width, &src_dst_height);
    // Mirrors use the desktop's raster extent, not this animation frame's. This
    // retains continuous sampling while matching the live draw at the handoff.
    if (scene_buffer->continuous_sampling) {
      src_dst_width = scene_buffer->sampling_reference_width;
      src_dst_height = scene_buffer->sampling_reference_height;
    }
    if (src_dst_width > 0 && fabs(snapped_src_box.width - src_dst_width) <= 1.0) {
      snapped_src_box.width = src_dst_width;
    }
    if (src_dst_height > 0 && fabs(snapped_src_box.height - src_dst_height) <= 1.0) {
      snapped_src_box.height = src_dst_height;
    }

    // Adopting a one-texel-larger destination extent deliberately reaches
    // past the source region so that sampling stays exactly texel-centered
    // and the final row or column duplicates the edge texel. Whether that
    // duplication needs the shader's sampling clamp depends on where the
    // excursion lands: past the texture boundary, GL_CLAMP_TO_EDGE already
    // produces the duplicated texel, but past an interior crop edge the
    // neighboring texel belongs to the client's transparent shadow margin
    // and only the clamp keeps it out. Restrict the clamp variant to that
    // interior case; applied to every draw it has caused full-session
    // flicker and tearing on NVIDIA.
    bool crosses_crop_edge = false;
    if (!wlr_fbox_empty(&sample_box)) {
      crosses_crop_edge = (snapped_src_box.x < sample_box.x && sample_box.x > 0)
          || (snapped_src_box.y < sample_box.y && sample_box.y > 0)
          || (snapped_src_box.x + snapped_src_box.width > sample_box.x + sample_box.width
              && sample_box.x + sample_box.width < texture->width)
          || (snapped_src_box.y + snapped_src_box.height > sample_box.y + sample_box.height
              && sample_box.y + sample_box.height < texture->height);
    }
    // Fractional sampling can put an edge fragment within half a texel of an
    // integer crop boundary. Bilinear filtering must not pull in CSD padding.
    if (scene_buffer->continuous_sampling && !wlr_fbox_empty(&sample_box)) {
      crosses_crop_edge |= sample_box.x > 0
          || sample_box.y > 0
          || sample_box.x + sample_box.width < texture->width
          || sample_box.y + sample_box.height < texture->height;
    }
    if (!crosses_crop_edge) {
      sample_box = (struct wlr_fbox){0};
    }

    struct fx_render_texture_options tex_options = {
        .base =
            (struct wlr_render_texture_options){
                .texture = texture,
                .src_box = snapped_src_box,
                .dst_box = dst_box,
                .transform = transform,
                .clip = &render_region, // Render with the smaller region, clipping CSD
                .alpha = &scene_buffer->opacity,
                .filter_mode = scene_buffer->filter_mode,
                .blend_mode = !data->output->scene->calculate_visibility || !pixman_region32_empty(&opaque)
                    ? WLR_RENDER_BLEND_MODE_PREMULTIPLIED
                    : WLR_RENDER_BLEND_MODE_NONE,
                .transfer_function = scene_buffer->transfer_function,
                .primaries = &primaries,
                .color_encoding = scene_buffer->color_encoding,
                .color_range = scene_buffer->color_range,
                .luminance_multiplier = &luminance_multiplier,
                .wait_timeline = scene_buffer->wait_timeline,
                .wait_point = scene_buffer->wait_point,
            },
        .clip_box = has_corner_box ? &corner_box : &dst_box,
        .corners = fx_corner_radii_scale(buffer_corners, data->scale),
        .clipped_region = {0},
        .sample_box = sample_box,
        .sampling_box = scene_buffer->continuous_sampling ? node_sampling_box(&logical_dst_box, data, &presentation)
                                                          : (struct wlr_fbox){0},
        .luminances = scene_buffer->luminances.reference > 0.0f ? &scene_buffer->luminances : NULL,
        .map_hdr_to_sdr = !data->hdr
            && (source_tf == WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ
                || scene_buffer->absolute_luminance
                || src_lum.max > src_lum.reference),
        .transfer_function_power = scene_buffer->transfer_function_power,
        .decode_transform = scene_buffer->decode_transform,
    };

    // TODO: Use the base wlr_render_pass_add_texture as a fast-path in the future
    fx_render_pass_add_texture(fx_pass, &tex_options);

    if (!data->suppress_sample
        && (!data->sampled_earlier
            || (data->capture_exclusion && !(scene_buffer->capture_outputs & (UINT64_C(1) << data->output->index))))
        && data->backdrop_group == NULL
        && !workspace_repeated(node, data)) {
      struct wlr_scene_output_sample_event sample_event = {
          .output = data->output,
          .direct_scanout = false,
          .release_timeline = data->output->in_timeline,
          .release_point = data->output->in_point,
      };
      if (data->capture_exclusion && data->effect_capture) {
        scene_buffer->capture_outputs |= UINT64_C(1) << data->output->index;
      }
      wl_signal_emit_mutable(&scene_buffer->events.output_sample, &sample_event);
    }

    if (entry->highlight_transparent_region) {
      wlr_render_pass_add_rect(
          data->render_pass,
          &(struct wlr_render_rect_options){
              .box = dst_box,
              .color = {.r = 0, .g = 0.3, .b = 0, .a = 0.3},
              .clip = &opaque,
          }
      );
    }
    break;
  case WLR_SCENE_NODE_SHADOW:;
    struct wlr_scene_shadow* scene_shadow = wlr_scene_shadow_from_node(node);

    struct wlr_box shadow_clipped_region_box = scene_shadow->clipped_region.area;
    struct fx_corner_radii shadow_clipped_corners = scene_shadow->clipped_region.corners;

    // Node relative -> Root relative
    shadow_clipped_region_box.x += x;
    shadow_clipped_region_box.y += y;

    transform_node_box(&shadow_clipped_region_box, data, node);
    fx_corner_radii_transform(node_transform, &shadow_clipped_corners);

    struct fx_render_box_shadow_options shadow_options = {
        .box = dst_box,
        .clipped_region =
            {
                .area = shadow_clipped_region_box,
                .corners = fx_corner_radii_scale(shadow_clipped_corners, data->scale),
                .inside = scene_shadow->clipped_region.inside,
            },
        .blur_sigma = scene_shadow->blur_sigma * data->scale,
        .corner_radius = scene_shadow->corner_radius * data->scale,
        .color =
            {
                .r = scene_shadow->color[0],
                .g = scene_shadow->color[1],
                .b = scene_shadow->color[2],
                .a = scene_shadow->color[3],
            },
        .clip = &render_region,
    };
    fx_render_pass_add_box_shadow(fx_pass, &shadow_options);
    break;
  case WLR_SCENE_NODE_OPTIMIZED_BLUR:;
    if (!data->has_optimized_blur_consumer || (data->capture_exclusion && data->effect_capture)) {
      break;
    }
    struct wlr_scene_optimized_blur* scene_blur = wlr_scene_optimized_blur_from_node(node);
    // Re-render the optimized blur buffer when needed. Retry rendering
    // until there's a visible blur_node. A stale cache waits for a dirty mark.
    if (fx_pass->has_blur && is_scene_blur_enabled(&scene->blur_data) && scene_blur->dirty) {
      const float opacity = 1.0f;
      enum wl_output_transform transform = wlr_output_transform_invert(data->transform);
      transform = wlr_output_transform_compose(transform, data->transform);
      struct fx_render_blur_pass_options blur_options = {
          .tex_options =
              {.base =
                   {
                       .transform = transform,
                       .alpha = &opacity,
                       .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
                       .dst_box = dst_box,
                   },
               .clip_box = &dst_box,
               .discard_transparent = false,
               .clipped_region = {0}},
          .blur_data = &scene->blur_data,
          .blur_strength = 1.0f,
      };
      bool result = fx_render_pass_add_optimized_blur(fx_pass, &blur_options);
      if (result) {
        scene_blur->dirty = false;
      }
    }
    break;
  case WLR_SCENE_NODE_BLUR:;
    struct wlr_scene_blur* blur = wlr_scene_blur_from_node(node);
    if (!scene_blur_node_effective(scene, blur, NULL)) {
      break;
    }
    // Visibility grows by a physical pixel at fractional scales. Clip the blur to the pixels whose centers its
    // region covers; fractional presentation already applied that clip above.
    struct scene_node_clip* blur_clip = scene_node_clip_try_get(node);
    if (blur_clip != NULL && !presentation.active) {
      pixman_region32_t exact;
      pixman_region32_init(&exact);
      pixman_region32_copy(&exact, &blur_clip->region);
      pixman_region32_translate(&exact, x, y);
      logical_to_buffer_pixel_centers(&exact, data);
      pixman_region32_intersect(&render_region, &render_region, &exact);
      pixman_region32_fini(&exact);
      if (pixman_region32_empty(&render_region)) {
        break;
      }
    }

    struct wlr_texture* tex = NULL;
    struct wlr_scene_buffer* mask = wlr_scene_blur_get_transparency_mask_source(blur);

    enum wl_output_transform mask_transform = WL_OUTPUT_TRANSFORM_NORMAL;
    struct wlr_fbox mask_src_box = {0};
    struct blur_mask_collector mask_col = {
        .data = data,
        .render_region = &render_region,
    };
    if (mask != NULL && blur->ignore_alpha > 0.0f) {
      struct wlr_scene_surface* mask_surface = wlr_scene_surface_try_from_buffer(mask);
      mask_col.root_surface = mask_surface != NULL ? mask_surface->surface : NULL;
      // Surface-backed masks collect every buffer in the parent tree belonging to the same root surface (so subsurfaces
      // contribute to the stencil). Non-surface buffers (e.g. overview card mirrors) collect all sibling buffers in the
      // parent tree, since a card tree holds only that window's mirrored buffers.
      struct wlr_scene_node* walk_root = node->parent != NULL ? &node->parent->node : &mask->node;
      int root_lx = 0, root_ly = 0;
      if (wlr_scene_node_coords(walk_root, &root_lx, &root_ly)) {
        // wlr_scene_node_for_each_buffer starts at (0, 0) and adds walk_root->x/y itself, so subtract them to land
        // on scene-absolute coordinates.
        mask_col.origin_x = root_lx - walk_root->x;
        mask_col.origin_y = root_ly - walk_root->y;
        wlr_scene_node_for_each_buffer(walk_root, collect_blur_mask_buffer, &mask_col);
        for (size_t i = 0; i < mask_col.count; i++) {
          mask_col.items[i].clip_box = &mask_col.clip_boxes[i];
          mask_col.items[i].base.alpha = &mask_col.opacities[i];
        }
      }
      if (mask_col.count == 0) {
        tex = scene_buffer_get_texture(mask, data->output->output->renderer);
        mask_transform = wlr_output_transform_invert(mask->transform);
        mask_transform = wlr_output_transform_compose(mask_transform, data->transform);
        mask_src_box = mask->src_box;
      }
    } else if (mask != NULL) {
      tex = scene_buffer_get_texture(mask, data->output->output->renderer);
      mask_transform = wlr_output_transform_invert(mask->transform);
      mask_transform = wlr_output_transform_compose(mask_transform, data->transform);
      mask_src_box = mask->src_box;
    }

    struct fx_corner_radii blur_corners = blur->corners;
    fx_corner_radii_transform(node_transform, &blur_corners);
    struct wlr_box blur_clip_box = blur->clipped_region.area;
    struct fx_corner_radii blur_clip_corners = blur->clipped_region.corners;
    blur_clip_box.x += x;
    blur_clip_box.y += y;
    transform_node_box(&blur_clip_box, data, node);
    fx_corner_radii_transform(node_transform, &blur_clip_corners);

    struct fx_render_blur_pass_options blur_options = {
        .tex_options =
            {
                .base =
                    (struct wlr_render_texture_options){
                        .texture = tex,
                        .src_box = mask_src_box,
                        .dst_box = dst_box,
                        .transform = mask_transform,
                        .clip = &render_region,
                        .alpha = &blur->alpha,
                        .filter_mode = WLR_SCALE_FILTER_BILINEAR,
                        .blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
                    },
                .clip_box = &dst_box,
                .corners = fx_corner_radii_scale(blur_corners, data->scale),
                .discard_transparent = false,
            },
        .mask_textures = mask_col.items,
        .mask_texture_count = mask_col.count,
        .use_optimized_blur = blur->should_only_blur_bottom_layer && !(data->capture_exclusion && data->effect_capture),
        .blur_data = &scene->blur_data,
        .ignore_alpha = mask != NULL ? blur->ignore_alpha : 0.0f,
        .blur_strength = blur->strength,
        .clipped_region = {
            .area = blur_clip_box,
            .corners = fx_corner_radii_scale(blur_clip_corners, data->scale),
            .inside = blur->clipped_region.inside,
        },
    };
    fx_render_pass_add_blur(fx_pass, &blur_options);
    free(mask_col.items);
    free(mask_col.clip_boxes);
    free(mask_col.opacities);
    break;
  }

  pixman_region32_fini(&opaque);
  pixman_region32_fini(&render_region);
}

static bool node_belongs_to(struct wlr_scene_node* node, struct wlr_scene_node* ancestor) {
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    if (node == ancestor) {
      return true;
    }
  }
  return false;
}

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

// Capture allocations round to 128 px blocks, so a moving margin keeps reusing them.
static int round_capture_extent(int extent) { return (extent + 127) / 128 * 128; }

// Clamps `box` to the target buffer and rounds its extent up to 128 px
// within the target before edge clamping so sliding across an edge keeps size constant.
static struct wlr_box quantize_capture_box(struct wlr_box box, int target_w, int target_h) {
  const struct wlr_box target = {.width = target_w, .height = target_h};
  struct wlr_box clipped;
  if (!wlr_box_intersection(&clipped, &box, &target)) {
    return (struct wlr_box){0};
  }
  const int w = MIN(round_capture_extent(box.width), target_w);
  const int h = MIN(round_capture_extent(box.height), target_h);
  const int x = MIN(MAX(box.x, 0), target_w - w);
  const int y = MIN(MAX(box.y, 0), target_h - h);
  return (struct wlr_box){.x = x, .y = y, .width = w, .height = h};
}

static struct wlr_box box_union(struct wlr_box a, struct wlr_box b) {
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

static bool blur_node_in_suboutput_capture(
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

static void render_animated_range(
    struct render_list_entry* entries, int high, int low, struct wlr_scene_node* stop, const struct render_data* data
);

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
  // Ancestor (workspace/overview) shaders already enclose both window and
  // shadow. Capture only the window's own effects, never those ancestors twice.
  // Closing snapshots follow their captured alpha even when the effect only
  // fades: the client may already have cleared its content before unmap.
  bool animated = false;
  if (data->effects == NULL) {
    return false;
  }
  struct scene_animation* effect;
  wl_list_for_each(effect, &data->effects->animations, link) {
    if (!node_belongs_to(effect->node, source)) {
      continue;
    }
    for (unsigned i = 0; i < FX_ANIMATION_SLOTS && !animated; i++) {
      const struct fx_effect_shader* shader = effect->shaders[i];
      animated = shader != NULL
          && shader->renderer == pass->buffer->renderer
          && (i == FX_SLOT_WINDOWS_OUT || !shader->shape_preserving);
    }
    if (animated) {
      break;
    }
  }
  if (!animated) {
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
  const struct wlr_box caster_box = quantize_capture_box(
      box_union(source_box, shadow_box), pass->buffer->buffer->width, pass->buffer->buffer->height
  );
  if (wlr_box_empty(&caster_box)) {
    return true;
  }
  if (!fx_render_pass_begin_animation_box(pass, &caster_box)) {
    return false;
  }
  const bool reusable =
      cached->texture == NULL && shadow_capture_reusable(data, shadow_index, source, outer_stop, high, low);
  struct render_data capture;
  init_capture_render_data(&capture, data, &caster_box);
  capture.shadow_capture = true;
  capture.suppress_sample = !reusable;
  render_animated_range(data->entries, high, low, stop, &capture);
  pixman_region32_fini(&capture.damage);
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
  struct wlr_box origin = {.width = 1, .height = 1};
  struct wlr_box offset = {
      .x = node->blur_sigma - node->clipped_region.area.x,
      .y = node->blur_sigma - node->clipped_region.area.y,
      .width = 1,
      .height = 1,
  };
  transform_output_box(&origin, data);
  transform_output_box(&offset, data);
  struct wlr_texture* reused = NULL;
  bool rendered = fx_render_pass_end_animation_shadow(
      pass, node->blur_sigma * data->scale, offset.x - origin.x, offset.y - origin.y, shadow->color, &clip,
      reusable ? &reused : NULL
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

static bool region_touches_box(const pixman_region32_t* region, const struct wlr_box* box) {
  const pixman_box32_t rect = {.x1 = box->x, .y1 = box->y, .x2 = box->x + box->width, .y2 = box->y + box->height};
  return pixman_region32_contains_rectangle(region, &rect) != PIXMAN_REGION_OUT;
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
    if (!fx_slot_in_place(slot) || shader == NULL || shader->renderer != pass->buffer->renderer) {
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

static bool
animation_effect_box(struct scene_animation* animation, const struct render_data* data, struct wlr_box* box);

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

static void render_background(
    struct wlr_render_pass* render_pass, const struct wlr_scene* scene, const struct wlr_buffer* buffer,
    const pixman_region32_t* clip, enum wlr_render_blend_mode blend_mode
);

static void render_animated_range(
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
      const struct wlr_box drawn_box = region_to_buffer_box(&bounds, expand, data);
      anim_box = quantize_capture_box(drawn_box, pass->buffer->buffer->width, pass->buffer->buffer->height);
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
            .light = slot == FX_SLOT_BORDER_EFFECT
                    && animation->light != NULL
                    && animation->light->rect->node.enabled
                    && !data->shadow_capture
                    && (!data->effect_capture || data->capture_exclusion)
                    && data->backdrop_group == NULL
                ? (data->effect_capture ? animation->light->capture_cache : animation->light->cache)
                : NULL,
            .role = data->effect_capture ? 1 : 0,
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

static void scene_handle_linux_dmabuf_v1_destroy(struct wl_listener* listener, void* data) {
  struct wlr_scene* scene = wl_container_of(listener, scene, linux_dmabuf_v1_destroy);
  wl_list_remove(&scene->linux_dmabuf_v1_destroy.link);
  wl_list_init(&scene->linux_dmabuf_v1_destroy.link);
  scene->linux_dmabuf_v1 = NULL;
}

void wlr_scene_set_linux_dmabuf_v1(struct wlr_scene* scene, struct wlr_linux_dmabuf_v1* linux_dmabuf_v1) {
  assert(scene->linux_dmabuf_v1 == NULL);
  scene->linux_dmabuf_v1 = linux_dmabuf_v1;
  scene->linux_dmabuf_v1_destroy.notify = scene_handle_linux_dmabuf_v1_destroy;
  wl_signal_add(&linux_dmabuf_v1->events.destroy, &scene->linux_dmabuf_v1_destroy);
}

static void scene_handle_gamma_control_manager_v1_set_gamma(struct wl_listener* listener, void* data) {
  const struct wlr_gamma_control_manager_v1_set_gamma_event* event = data;
  struct wlr_scene* scene = wl_container_of(listener, scene, gamma_control_manager_v1_set_gamma);
  struct wlr_scene_output* output = wlr_scene_get_scene_output(scene, event->output);
  if (!output) {
    // this scene might not own this output.
    return;
  }

  output->gamma_lut_changed = true;
  output->gamma_lut = event->control;
  wlr_color_transform_unref(output->gamma_lut_color_transform);
  output->gamma_lut_color_transform = wlr_gamma_control_v1_get_color_transform(event->control);
  wlr_output_schedule_frame(output->output);
}

static void scene_handle_gamma_control_manager_v1_destroy(struct wl_listener* listener, void* data) {
  struct wlr_scene* scene = wl_container_of(listener, scene, gamma_control_manager_v1_destroy);
  wl_list_remove(&scene->gamma_control_manager_v1_destroy.link);
  wl_list_init(&scene->gamma_control_manager_v1_destroy.link);
  wl_list_remove(&scene->gamma_control_manager_v1_set_gamma.link);
  wl_list_init(&scene->gamma_control_manager_v1_set_gamma.link);
  scene->gamma_control_manager_v1 = NULL;

  struct wlr_scene_output* output;
  wl_list_for_each(output, &scene->outputs, link) {
    output->gamma_lut_changed = false;
    output->gamma_lut = NULL;
    wlr_color_transform_unref(output->gamma_lut_color_transform);
    output->gamma_lut_color_transform = NULL;
  }
}

void wlr_scene_set_gamma_control_manager_v1(
    struct wlr_scene* scene, struct wlr_gamma_control_manager_v1* gamma_control
) {
  assert(scene->gamma_control_manager_v1 == NULL);
  scene->gamma_control_manager_v1 = gamma_control;

  scene->gamma_control_manager_v1_destroy.notify = scene_handle_gamma_control_manager_v1_destroy;
  wl_signal_add(&gamma_control->events.destroy, &scene->gamma_control_manager_v1_destroy);
  scene->gamma_control_manager_v1_set_gamma.notify = scene_handle_gamma_control_manager_v1_set_gamma;
  wl_signal_add(&gamma_control->events.set_gamma, &scene->gamma_control_manager_v1_set_gamma);
}

static void scene_handle_color_manager_v1_destroy(struct wl_listener* listener, void* data) {
  struct wlr_scene* scene = wl_container_of(listener, scene, color_manager_v1_destroy);
  wl_list_remove(&scene->color_manager_v1_destroy.link);
  wl_list_init(&scene->color_manager_v1_destroy.link);
  scene->color_manager_v1 = NULL;
}

void wlr_scene_set_color_manager_v1(struct wlr_scene* scene, struct wlr_color_manager_v1* manager) {
  assert(scene->color_manager_v1 == NULL);
  scene->color_manager_v1 = manager;

  scene->color_manager_v1_destroy.notify = scene_handle_color_manager_v1_destroy;
  wl_signal_add(&manager->events.destroy, &scene->color_manager_v1_destroy);
}

static void scene_output_handle_destroy(struct wlr_addon* addon) {
  struct wlr_scene_output* scene_output = wl_container_of(addon, scene_output, addon);
  wlr_scene_output_destroy(scene_output);
}

static const struct wlr_addon_interface output_addon_impl = {
    .name = "wlr_scene_output",
    .destroy = scene_output_handle_destroy,
};

static void scene_node_output_update(
    struct wlr_scene_node* node, struct wl_list* outputs, struct wlr_scene_output* ignore,
    struct wlr_scene_output* force
) {
  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_tree* scene_tree = wlr_scene_tree_from_node(node);
    struct wlr_scene_node* child;
    wl_list_for_each(child, &scene_tree->children, link) { scene_node_output_update(child, outputs, ignore, force); }
    return;
  }

  update_node_update_outputs(node, outputs, ignore, force);
}

static void scene_output_update_geometry(struct wlr_scene_output* scene_output, bool force_update) {
  scene_output_damage_whole(scene_output);

  scene_node_output_update(
      &scene_output->scene->tree.node, &scene_output->scene->outputs, NULL, force_update ? scene_output : NULL
  );
}

// A committed buffer acknowledges its damage, or all pending damage when it carries none.
static void
scene_output_acknowledge_damage(struct wlr_scene_output* scene_output, const struct wlr_output_state* state) {
  if (state->committed & WLR_OUTPUT_STATE_DAMAGE) {
    pixman_region32_subtract(
        &scene_output->pending_commit_damage, &scene_output->pending_commit_damage, &state->damage
    );
  } else {
    pixman_region32_fini(&scene_output->pending_commit_damage);
    pixman_region32_init(&scene_output->pending_commit_damage);
  }
}

static void
render_workspace_scene(const struct wlr_scene_output_state_options* options, const struct render_data* data) {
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

struct scene_output_effects {
  struct wlr_addon addon;
  struct wlr_scene_output* output;
  struct wl_listener destroy;
  bool in_capture;
  bool capture_was_pending;
  float audio[FX_AUDIO_VALUES];
  struct fx_effect_shader* screen;
  struct fx_animation_parameters screen_parameters;
  struct fx_animation_history screen_history;
  struct fx_effect_shader* cursor;
  struct fx_animation_parameters cursor_parameters;
  struct fx_animation_history cursor_history;
  int cursor_radius;
  uint64_t motion_time;
  unsigned motion_count;
  struct {
    double x, y;
    uint64_t time;
  } motion[64];
  double pointer_x, pointer_y; // layout coordinates
  bool pointer_visible;        // shown and inside the output
};

// Drops the effect captures this scene output saved into its swapchain buffers.
static void output_effects_release_capture(struct wlr_scene_output* scene_output) {
  struct wlr_renderer* renderer = scene_output->output->renderer;
  if (renderer == NULL || !wlr_renderer_is_fx(renderer)) {
    return;
  }
  struct fx_renderer* fx_renderer = fx_get_renderer(renderer);
  // Dropping a capture removes its framebuffer from this list: rescan after each.
  bool released;
  do {
    released = false;
    struct fx_framebuffer* buffer;
    wl_list_for_each(buffer, &fx_renderer->buffers, link) {
      if (buffer->effect_capture_owner == scene_output) {
        fx_framebuffer_release_effect_capture(buffer);
        released = true;
        break;
      }
    }
  } while (released);
}

static void scene_output_effects_destroy(struct wlr_addon* addon) {
  struct scene_output_effects* effects = wl_container_of(addon, effects, addon);
  output_effects_release_capture(effects->output);
  effects->output->output_effects_configured = false;
  fx_effect_shader_unref(effects->screen);
  fx_effect_shader_unref(effects->cursor);
  fx_animation_history_finish(&effects->screen_history);
  fx_animation_history_finish(&effects->cursor_history);
  wl_list_remove(&effects->destroy.link);
  wlr_addon_finish(addon);
  free(effects);
}

static const struct wlr_addon_interface scene_output_effects_impl = {
    .name = "scene_output_effects",
    .destroy = scene_output_effects_destroy,
};

static void scene_output_effects_handle_destroy(struct wl_listener* listener, void* data) {
  struct scene_output_effects* effects = wl_container_of(listener, effects, destroy);
  scene_output_effects_destroy(&effects->addon);
}

static struct scene_output_effects* scene_output_effects_get(struct wlr_scene_output* output, bool create) {
  struct wlr_addon* addon = wlr_addon_find(&output->output->addons, output, &scene_output_effects_impl);
  if (addon != NULL) {
    struct scene_output_effects* effects = wl_container_of(addon, effects, addon);
    return effects;
  }
  if (!create) {
    return NULL;
  }
  struct scene_output_effects* effects = calloc(1, sizeof(*effects));
  if (effects == NULL) {
    return NULL;
  }
  effects->output = output;
  fx_animation_history_init(&effects->screen_history);
  fx_animation_history_init(&effects->cursor_history);
  wlr_addon_init(&effects->addon, &output->output->addons, output, &scene_output_effects_impl);
  effects->destroy.notify = scene_output_effects_handle_destroy;
  wl_signal_add(&output->events.destroy, &effects->destroy);
  return effects;
}

static bool effect_reads_audio(struct fx_effect_shader* shader) {
  return fx_effect_shader_reads(shader, "umbriel_audio_bands") || fx_effect_shader_reads(shader, "umbriel_audio_ready");
}

bool wlr_scene_output_audio_active(struct wlr_scene_output* output) {
  if (!output->output->enabled) {
    return false;
  }
  struct scene_output_effects* out = scene_output_effects_get(output, false);
  if (out != NULL && (effect_reads_audio(out->screen) || (out->pointer_visible && effect_reads_audio(out->cursor)))) {
    return true;
  }
  struct scene_effects* effects = scene_effects_get(output->scene, false);
  if (effects == NULL) {
    return false;
  }
  struct wlr_box box = {.x = output->x, .y = output->y};
  wlr_output_effective_resolution(output->output, &box.width, &box.height);
  struct scene_animation* animation;
  wl_list_for_each(animation, &effects->animations, link) {
    for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
      if (effect_reads_audio(animation->shaders[slot]) && wlr_scene_node_visible_in_box(animation->node, &box)) {
        return true;
      }
    }
  }
  return false;
}

void wlr_scene_output_set_effect_audio(struct wlr_scene_output* output, const float audio[FX_AUDIO_VALUES]) {
  struct scene_output_effects* effects = scene_output_effects_get(output, audio[FX_AUDIO_BANDS] != 0);
  if (effects == NULL || memcmp(effects->audio, audio, sizeof(effects->audio)) == 0) {
    return;
  }
  memcpy(effects->audio, audio, sizeof(effects->audio));
  if (wlr_scene_output_audio_active(output)) {
    scene_output_damage_whole(output);
  }
}

// Drops the capture-role feedback history of every effect on `output` only.
static void scene_reset_capture_histories(struct wlr_scene* scene, struct wlr_output* output) {
  struct wlr_scene_output* scene_output = wlr_scene_get_scene_output(scene, output);
  struct scene_output_effects* output_effects =
      scene_output != NULL ? scene_output_effects_get(scene_output, false) : NULL;
  if (output_effects != NULL) {
    fx_animation_history_reset_role(&output_effects->screen_history, output, 1);
    fx_animation_history_reset_role(&output_effects->cursor_history, output, 1);
  }
  struct scene_effects* effects = scene_effects_get(scene, false);
  if (effects == NULL) {
    return;
  }
  struct scene_animation* animation;
  wl_list_for_each(animation, &effects->animations, link) {
    if (animation->light != NULL) {
      fx_effect_light_cache_destroy(animation->light->capture_cache);
      animation->light->capture_cache = NULL;
    }
    for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
      fx_animation_history_reset_role(&animation->histories[slot], output, 1);
    }
  }
}

void wlr_scene_output_set_effect_capture_policy(struct wlr_scene_output* output, bool in_capture) {
  // The default (false) needs no state, so only true creates the addon.
  struct scene_output_effects* effects = scene_output_effects_get(output, in_capture);
  if (effects == NULL || effects->in_capture == in_capture) {
    return;
  }
  effects->in_capture = in_capture;
  scene_reset_capture_histories(output->scene, output->output);
  output_effects_release_capture(output);
  scene_output_damage_whole(output);
}

// The cursor effect's square in output-local logical coordinates on an output
// `width` x `height` logical px.
static struct wlr_box output_effects_cursor_box(const struct scene_output_effects* effects, int width, int height) {
  const struct wlr_scene_output* output = effects->output;
  if (effects->cursor_radius <= 0) {
    return (struct wlr_box){.width = width, .height = height};
  }
  const int r = effects->cursor_radius;
  struct wlr_box box = {
      .x = (int)floor(effects->pointer_x - output->x) - r,
      .y = (int)floor(effects->pointer_y - output->y) - r,
      .width = 2 * r + 1,
      .height = 2 * r + 1,
  };
  for (unsigned i = 0; i < effects->motion_count; ++i) {
    const int x = (int)floor(effects->motion[i].x - output->x) - r;
    const int y = (int)floor(effects->motion[i].y - output->y) - r;
    const int right = box.x + box.width > x + 2 * r + 1 ? box.x + box.width : x + 2 * r + 1;
    const int bottom = box.y + box.height > y + 2 * r + 1 ? box.y + box.height : y + 2 * r + 1;
    box.x = x < box.x ? x : box.x;
    box.y = y < box.y ? y : box.y;
    box.width = right - box.x;
    box.height = bottom - box.y;
  }
  return box;
}

static void output_effects_damage_cursor(struct scene_output_effects* effects) {
  if (effects->cursor == NULL || !effects->pointer_visible) {
    return;
  }
  struct wlr_scene_output* output = effects->output;
  int width, height;
  wlr_output_effective_resolution(output->output, &width, &height);
  const struct wlr_box box = output_effects_cursor_box(effects, width, height);
  pixman_region32_t damage;
  pixman_region32_init_rect(&damage, box.x, box.y, box.width, box.height);
  scale_region(&damage, output->output->scale, true);
  output_to_buffer_coords(&damage, output->output);
  scene_output_damage(output, &damage);
  pixman_region32_fini(&damage);
}

bool wlr_scene_output_cursor_motion_active(struct wlr_scene_output* output) {
  struct scene_output_effects* effects = scene_output_effects_get(output, false);
  return effects != NULL && effects->pointer_visible && effects->motion_count > 0;
}

void wlr_scene_output_set_effect_time(struct wlr_scene_output* output, uint64_t msec) {
  struct scene_output_effects* effects = scene_output_effects_get(output, false);
  if (effects == NULL || effects->motion_time == msec) {
    return;
  }
  if (effects->motion_count > 0) {
    output_effects_damage_cursor(effects);
  }
  const unsigned lifetime = fx_effect_shader_reads(effects->cursor, "umbriel_pointer_path") ? 2000u : 300u;
  unsigned expired = 0;
  while (expired < effects->motion_count
         && (msec < effects->motion[expired].time || msec - effects->motion[expired].time >= lifetime)) {
    ++expired;
  }
  effects->motion_count -= expired;
  memmove(effects->motion, effects->motion + expired, effects->motion_count * sizeof(effects->motion[0]));
  effects->motion_time = msec;
}

static void output_effects_update_configured(struct scene_output_effects* effects) {
  effects->output->output_effects_configured = effects->screen != NULL || effects->cursor != NULL;
}

static const struct fx_animation_parameters output_effects_no_parameters = {0};

void wlr_scene_output_set_screen_effect(
    struct wlr_scene_output* output, struct fx_effect_shader* shader, const struct fx_animation_parameters* parameters
) {
  struct scene_output_effects* effects = scene_output_effects_get(output, shader != NULL);
  if (effects == NULL) {
    return;
  }
  if (parameters == NULL) {
    parameters = &output_effects_no_parameters;
  }
  if (effects->screen == shader && (shader == NULL || parameters_equal(parameters, &effects->screen_parameters))) {
    return;
  }
  if (effects->screen != shader) {
    fx_animation_history_reset(&effects->screen_history);
  }
  fx_effect_shader_unref(effects->screen);
  effects->screen = fx_effect_shader_ref(shader);
  effects->screen_parameters = *parameters;
  output_effects_update_configured(effects);
  scene_output_damage_whole(output);
}

void wlr_scene_output_set_cursor_effect(
    struct wlr_scene_output* output, struct fx_effect_shader* shader, const struct fx_animation_parameters* parameters,
    int radius
) {
  struct scene_output_effects* effects = scene_output_effects_get(output, shader != NULL);
  if (effects == NULL) {
    return;
  }
  if (parameters == NULL) {
    parameters = &output_effects_no_parameters;
  }
  if (effects->cursor == shader
      && effects->cursor_radius == radius
      && (shader == NULL || parameters_equal(parameters, &effects->cursor_parameters))) {
    return;
  }
  output_effects_damage_cursor(effects);
  // Pointer updates are dropped without a program, so a new one waits for the next push.
  if (effects->cursor != shader) {
    fx_animation_history_reset(&effects->cursor_history);
    effects->pointer_visible = false;
    effects->motion_count = 0;
  }
  fx_effect_shader_unref(effects->cursor);
  effects->cursor = fx_effect_shader_ref(shader);
  effects->cursor_radius = radius;
  effects->cursor_parameters = *parameters;
  output_effects_update_configured(effects);
  output_effects_damage_cursor(effects);
}

void wlr_scene_output_set_effect_pointer(struct wlr_scene_output* output, double lx, double ly, bool visible) {
  if (!output->output_effects_configured) {
    return;
  }
  struct scene_output_effects* effects = scene_output_effects_get(output, false);
  if (effects == NULL || effects->cursor == NULL) {
    return;
  }
  int width, height;
  wlr_output_effective_resolution(output->output, &width, &height);
  const bool inside = lx >= output->x && ly >= output->y && lx < output->x + width && ly < output->y + height;
  const bool shown = visible && inside;
  if (effects->pointer_visible == shown && effects->pointer_x == lx && effects->pointer_y == ly) {
    return;
  }
  output_effects_damage_cursor(effects);
  if (effects->pointer_visible && !shown) {
    fx_animation_history_reset(&effects->cursor_history);
  }
  if (!shown) {
    effects->motion_count = 0;
  } else if (
      (fx_effect_shader_reads(effects->cursor, "umbriel_pointer_history")
       || fx_effect_shader_reads(effects->cursor, "umbriel_pointer_path"))
      && (!effects->pointer_visible || effects->pointer_x != lx || effects->pointer_y != ly)
  ) {
    // Keep the newest event while spacing older samples by about one 30 Hz frame.
    unsigned count = effects->motion_count;
    if (count >= 2 && effects->motion_time - effects->motion[count - 2].time < 32) {
      --count;
    }
    const unsigned capacity = fx_effect_shader_reads(effects->cursor, "umbriel_pointer_path") ? 64 : 8;
    if (count == capacity) {
      memmove(effects->motion, effects->motion + 1, (capacity - 1) * sizeof(effects->motion[0]));
      --count;
    }
    effects->motion[count].x = lx;
    effects->motion[count].y = ly;
    effects->motion[count].time = effects->motion_time;
    effects->motion_count = count + 1;
  }
  effects->pointer_x = lx;
  effects->pointer_y = ly;
  effects->pointer_visible = shown;
  output_effects_damage_cursor(effects);
}

static bool output_effects_active(const struct scene_output_effects* effects) {
  return effects != NULL && (effects->screen != NULL || (effects->cursor != NULL && effects->pointer_visible));
}

// Runs one output slot in place over `logical_box` of what the target holds.
// Nothing runs when the damage misses the box, so feedback history carries over.
static void render_output_effect(
    struct fx_effect_shader* shader, const struct fx_animation_parameters* parameters,
    struct fx_animation_history* history, const struct wlr_box* logical_box, const float* pointer,
    const struct fx_cursor_path* pointer_path, const struct render_data* data
) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  if (shader == NULL || shader->renderer != pass->buffer->renderer) {
    return;
  }
  struct wlr_box box = *logical_box;
  transform_output_box(&box, data);
  if (!region_touches_box(&data->damage, &box)) {
    return;
  }
  const struct fx_effect_composite composite = {
      .shader = shader,
      .parameters = parameters,
      .audio = data->audio,
      .box = box,
      .logical_box = *logical_box,
      .transform = data->transform,
      .capture_clip = &data->damage,
      .output_clip = &data->damage,
      .history = history,
      .output = data->output->output,
      .update_history = true,
      .role = data->effect_capture ? 1 : 0,
      .pointer = pointer,
      .pointer_path = pointer_path,
  };
  fx_render_pass_effect_in_place(pass, &composite);
}

// The screen slot, then the cursor slot over its result.
static void render_output_effects(struct scene_output_effects* effects, const struct render_data* data) {
  if (effects == NULL || (data->effect_capture && !data->include_capture_effects)) {
    return;
  }
  const struct wlr_box whole = {.width = data->logical.width, .height = data->logical.height};
  render_output_effect(
      effects->screen, &effects->screen_parameters, &effects->screen_history, &whole, NULL, NULL, data
  );
  if (effects->cursor == NULL || !effects->pointer_visible) {
    return;
  }
  const struct wlr_box box = output_effects_cursor_box(effects, data->logical.width, data->logical.height);
  const float pointer[2] = {
      box.width > 0 ? (float)((effects->pointer_x - effects->output->x - box.x) / box.width) : 0,
      box.height > 0 ? (float)((effects->pointer_y - effects->output->y - box.y) / box.height) : 0,
  };
  struct fx_animation_parameters parameters = effects->cursor_parameters;
  struct fx_uniform* count = fx_parameters_add_uniform(&parameters, "umbriel_pointer_count", FX_UNIFORM_INT, 1);
  struct fx_uniform* history = fx_parameters_add_uniform(&parameters, "umbriel_pointer_history", FX_UNIFORM_VEC4, 8);
  struct fx_cursor_path path = {.count = effects->motion_count};
  if (count != NULL && history != NULL) {
    count->ints[0] = effects->motion_count;
    for (unsigned i = 0; i < effects->motion_count; ++i) {
      path.points[i][0] = (effects->motion[i].x - effects->output->x - box.x) / box.width;
      path.points[i][1] = (effects->motion[i].y - effects->output->y - box.y) / box.height;
      path.points[i][2] = (effects->motion_time - effects->motion[i].time) / 1000.0f;
      path.points[i][3] = (effects->motion[i].time % 60000) / 1000.0f;
      if (i < 8) {
        memcpy(history->floats + 4 * i, path.points[i], 4 * sizeof(float));
      }
    }
  }
  render_output_effect(effects->cursor, &parameters, &effects->cursor_history, &box, pointer, &path, data);
}

void wlr_scene_output_damage_whole_for_test(struct wlr_scene_output* scene_output) {
  scene_output_damage_whole(scene_output);
}

void wlr_scene_output_acknowledge_damage_for_test(
    struct wlr_scene_output* scene_output, const struct wlr_output_state* state
) {
  scene_output_acknowledge_damage(scene_output, state);
}

static bool scene_output_hdr_white_point_active(
    const struct wlr_scene_output* scene_output, const struct wlr_output_image_description* description
) {
  return scene_output->hdr_white_point_active
      && description != NULL
      && description->transfer_function == WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ;
}

static void scene_output_update_hdr_white_point_cursor(
    struct wlr_scene_output* scene_output, const struct wlr_output_image_description* description, bool enabled
) {
  const bool lock = enabled && scene_output_hdr_white_point_active(scene_output, description);
  if (lock == scene_output->hdr_white_point_cursor_locked) {
    return;
  }

  wlr_output_lock_software_cursors(scene_output->output, lock);
  scene_output->hdr_white_point_cursor_locked = lock;
}

static void scene_output_handle_commit(struct wl_listener* listener, void* data) {
  struct wlr_scene_output* scene_output = wl_container_of(listener, scene_output, output_commit);
  struct wlr_output_event_commit* event = data;
  const struct wlr_output_state* state = event->state;

  scene_output_update_hdr_white_point_cursor(
      scene_output, scene_output->output->image_description, scene_output->output->enabled
  );

  // if the output has been committed with a certain damage, we know that region
  // will be acknowledged by the backend so we don't need to keep track of it
  // anymore
  if (state->committed & WLR_OUTPUT_STATE_BUFFER) {
    scene_output_acknowledge_damage(scene_output, state);
  }

  bool force_update =
      state->committed & (WLR_OUTPUT_STATE_TRANSFORM | WLR_OUTPUT_STATE_SCALE | WLR_OUTPUT_STATE_SUBPIXEL);

  if (force_update || state->committed & (WLR_OUTPUT_STATE_MODE | WLR_OUTPUT_STATE_ENABLED)) {
    scene_output_update_geometry(scene_output, force_update);
  }

  if (scene_output->scene->debug_damage_option == WLR_SCENE_DEBUG_DAMAGE_HIGHLIGHT
      && !wl_list_empty(&scene_output->damage_highlight_regions)) {
    wlr_output_schedule_frame(scene_output->output);
  }

  TRACY_WHEN_CONNECTED({
    // Queue a new frame as soon as possible when profiling
    wlr_output_schedule_frame(scene_output->output);
  })

  // Next time the output is enabled, try to re-apply the gamma LUT
  if (scene_output->scene->gamma_control_manager_v1
      && (state->committed & WLR_OUTPUT_STATE_ENABLED)
      && !scene_output->output->enabled) {
    scene_output->gamma_lut_changed = true;
  }
}
// Convert output damage to scene coordinates once.
static void scene_output_damage_output_space(struct wlr_scene_output* scene_output, const pixman_region32_t* damage) {
  struct wlr_output* output = scene_output->output;

  int width, height;
  wlr_output_transformed_resolution(output, &width, &height);

  pixman_region32_t transformed;
  pixman_region32_init(&transformed);
  pixman_region32_copy(&transformed, damage);
  wlr_region_transform(&transformed, &transformed, wlr_output_transform_invert(output->transform), width, height);
  scene_output_damage(scene_output, &transformed);
  pixman_region32_fini(&transformed);
}

static void scene_output_handle_damage(struct wl_listener* listener, void* data) {
  struct wlr_scene_output* scene_output = wl_container_of(listener, scene_output, output_damage);
  struct wlr_output_event_damage* event = data;

  scene_output_damage_output_space(scene_output, event->damage);
}

void wlr_scene_output_damage_box(struct wlr_scene_output* scene_output, const struct wlr_box* box) {
  pixman_region32_t damage;
  pixman_region32_init_rect(&damage, box->x, box->y, box->width, box->height);
  scene_output_damage_output_space(scene_output, &damage);
  pixman_region32_fini(&damage);
}

static void scene_output_handle_needs_frame(struct wl_listener* listener, void* data) {
  struct wlr_scene_output* scene_output = wl_container_of(listener, scene_output, output_needs_frame);
  wlr_output_schedule_frame(scene_output->output);
}

// The scene output itself goes with the output's addons, after every destroy listener has run. Until then a listener
// that moves nodes (such as a compositor rehoming a hidden workspace's windows) must not enter surfaces on the dying
// output: wlr_surface_send_enter would register wlr_output listeners that the running emission never reaches, and
// wlr_output_finish aborts on them. Leaving the scene's output list first keeps every later update away from it.
static void scene_output_handle_output_destroy(struct wl_listener* listener, void* data) {
  struct wlr_scene_output* scene_output = wl_container_of(listener, scene_output, output_destroy);
  struct wlr_scene* scene = scene_output->scene;
  scene_node_output_update(&scene->tree.node, &scene->outputs, scene_output, NULL);
  wl_list_remove(&scene_output->link);
  wl_list_init(&scene_output->link);
}

struct wlr_scene_output* wlr_scene_output_create(struct wlr_scene* scene, struct wlr_output* output) {
  struct wlr_scene_output* scene_output = calloc(1, sizeof(*scene_output));
  if (scene_output == NULL) {
    return NULL;
  }

  scene_output->output = output;
  scene_output->scene = scene;
  scene_output->direct_scanout_enabled = true;
  scene_output->direct_scanout_status = WLR_SCENE_DIRECT_SCANOUT_NO_CANDIDATE;
  scene_output->hdr_white_point[0] = scene_output->hdr_white_point[1] = scene_output->hdr_white_point[2] = 1.0f;
  wlr_addon_init(&scene_output->addon, &output->addons, scene, &output_addon_impl);

  wlr_damage_ring_init(&scene_output->damage_ring);
  pixman_region32_init(&scene_output->pending_commit_damage);
  wl_list_init(&scene_output->damage_highlight_regions);

  int prev_output_index = -1;
  struct wl_list* prev_output_link = &scene->outputs;

  struct wlr_scene_output* current_output;
  wl_list_for_each(current_output, &scene->outputs, link) {
    if (prev_output_index + 1 != current_output->index) {
      break;
    }

    prev_output_index = current_output->index;
    prev_output_link = &current_output->link;
  }

  int drm_fd = wlr_backend_get_drm_fd(output->backend);
  if (drm_fd >= 0
      && output->backend->features.timeline
      && output->renderer != NULL
      && output->renderer->features.timeline) {
    scene_output->in_timeline = wlr_drm_syncobj_timeline_create(drm_fd);
    scene_output->out_timeline = wlr_drm_syncobj_timeline_create(drm_fd);
    if (scene_output->in_timeline == NULL || scene_output->out_timeline == NULL) {
      wlr_drm_syncobj_timeline_unref(scene_output->in_timeline);
      wlr_drm_syncobj_timeline_unref(scene_output->out_timeline);
      return NULL;
    }
  }

  scene_output->index = prev_output_index + 1;
  assert(scene_output->index < 64);
  wl_list_insert(prev_output_link, &scene_output->link);

  wl_signal_init(&scene_output->events.destroy);

  scene_output->output_commit.notify = scene_output_handle_commit;
  wl_signal_add(&output->events.commit, &scene_output->output_commit);

  scene_output->output_damage.notify = scene_output_handle_damage;
  wl_signal_add(&output->events.damage, &scene_output->output_damage);

  scene_output->output_needs_frame.notify = scene_output_handle_needs_frame;
  wl_signal_add(&output->events.needs_frame, &scene_output->output_needs_frame);

  scene_output->output_destroy.notify = scene_output_handle_output_destroy;
  wl_signal_add(&output->events.destroy, &scene_output->output_destroy);

  scene_output_update_geometry(scene_output, false);

  return scene_output;
}

static void highlight_region_destroy(struct highlight_region* damage) {
  wl_list_remove(&damage->link);
  pixman_region32_fini(&damage->region);
  free(damage);
}

void wlr_scene_output_destroy(struct wlr_scene_output* scene_output) {
  if (scene_output == NULL) {
    return;
  }

  if (scene_output->hdr_white_point_cursor_locked) {
    wlr_output_lock_software_cursors(scene_output->output, false);
    scene_output->hdr_white_point_cursor_locked = false;
  }

  wl_signal_emit_mutable(&scene_output->events.destroy, NULL);

  if (scene_output->output->renderer != NULL && wlr_renderer_is_fx(scene_output->output->renderer)) {
    struct fx_renderer* renderer = fx_get_renderer(scene_output->output->renderer);
    struct fx_framebuffer* buffer;
    wl_list_for_each(buffer, &renderer->buffers, link) {
      if (buffer->capture_policy_owner == scene_output) {
        buffer->capture_policy_owner = NULL;
      }
    }
  }

  scene_node_output_update(&scene_output->scene->tree.node, &scene_output->scene->outputs, scene_output, NULL);

  assert(wl_list_empty(&scene_output->events.destroy.listener_list));

  struct highlight_region *damage, *tmp_damage;
  wl_list_for_each_safe(damage, tmp_damage, &scene_output->damage_highlight_regions, link) {
    highlight_region_destroy(damage);
  }

  wlr_addon_finish(&scene_output->addon);
  wlr_damage_ring_finish(&scene_output->damage_ring);
  pixman_region32_fini(&scene_output->pending_commit_damage);
  wl_list_remove(&scene_output->link);
  wl_list_remove(&scene_output->output_commit.link);
  wl_list_remove(&scene_output->output_damage.link);
  wl_list_remove(&scene_output->output_needs_frame.link);
  wl_list_remove(&scene_output->output_destroy.link);
  if (scene_output->in_timeline != NULL) {
    wlr_drm_syncobj_timeline_signal(scene_output->in_timeline, UINT64_MAX);
    wlr_drm_syncobj_timeline_unref(scene_output->in_timeline);
  }
  if (scene_output->out_timeline != NULL) {
    wlr_drm_syncobj_timeline_signal(scene_output->out_timeline, UINT64_MAX);
    wlr_drm_syncobj_timeline_unref(scene_output->out_timeline);
  }
  wlr_color_transform_unref(scene_output->gamma_lut_color_transform);
  wlr_color_transform_unref(scene_output->prev_gamma_lut_color_transform);
  wlr_color_transform_unref(scene_output->prev_supplied_color_transform);
  wlr_color_transform_unref(scene_output->combined_color_transform);
  wl_array_release(&scene_output->render_list);
  free(scene_output);
}

struct wlr_scene_output* wlr_scene_get_scene_output(struct wlr_scene* scene, struct wlr_output* output) {
  struct wlr_addon* addon = wlr_addon_find(&output->addons, scene, &output_addon_impl);
  if (addon == NULL) {
    return NULL;
  }
  struct wlr_scene_output* scene_output = wl_container_of(addon, scene_output, addon);
  return scene_output;
}

void wlr_scene_output_set_position(struct wlr_scene_output* scene_output, int lx, int ly) {
  if (scene_output->x == lx && scene_output->y == ly) {
    return;
  }

  scene_output->x = lx;
  scene_output->y = ly;

  scene_output_update_geometry(scene_output, false);
}

void wlr_scene_output_set_direct_scanout_enabled(struct wlr_scene_output* scene_output, bool enabled) {
  if (scene_output->direct_scanout_enabled == enabled) {
    return;
  }

  scene_output->direct_scanout_enabled = enabled;
  scene_output_damage_whole(scene_output);
}

enum wlr_scene_direct_scanout_status
wlr_scene_output_direct_scanout_status(const struct wlr_scene_output* scene_output) {
  return scene_output->direct_scanout_status;
}

struct wlr_scene_buffer* wlr_scene_output_direct_scanout_buffer(const struct wlr_scene_output* scene_output) {
  return scene_output->direct_scanout_buffer;
}

void wlr_scene_output_set_sdr_white_level(struct wlr_scene_output* scene_output, float nits) {
  assert(isfinite(nits) && nits >= 0.0f);
  if (scene_output->sdr_white_level == nits) {
    return;
  }

  scene_output->sdr_white_level = nits;
  scene_output->color_transform_dirty = true;
  scene_output_damage_whole(scene_output);
}

// Marks overlapping optimized-blur nodes dirty; emit_damage == false skips
// disabled subtrees and sets blur->dirty without emitting output damage.
static bool scene_output_mark_optimized_blur_dirty(
    const struct wlr_box* output_box, struct wlr_scene_node* node, bool emit_damage, struct wlr_box* dirty_bounds
) {
  if (!emit_damage && !node->enabled) {
    return false;
  }
  if (node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
    struct wlr_scene_optimized_blur* blur = wlr_scene_optimized_blur_from_node(node);
    struct wlr_box bounds = {.width = blur->width, .height = blur->height};
    struct wlr_box overlap;
    if (wlr_scene_node_coords(node, &bounds.x, &bounds.y) && wlr_box_intersection(&overlap, &bounds, output_box)) {
      if (emit_damage) {
        wlr_scene_optimized_blur_mark_dirty(blur);
      } else {
        blur->dirty = true;
      }
      if (dirty_bounds != NULL) {
        *dirty_bounds = box_union(*dirty_bounds, overlap);
      }
      return true;
    }
    return false;
  }
  bool marked = false;
  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_node* child;
    struct wlr_scene_tree* tree = wlr_scene_tree_from_node(node);
    wl_list_for_each(child, &tree->children, link) {
      marked |= scene_output_mark_optimized_blur_dirty(output_box, child, emit_damage, dirty_bounds);
    }
  }
  return marked;
}

bool wlr_scene_output_set_sdr_transfer_function(
    struct wlr_scene_output* scene_output, enum wlr_color_transfer_function transfer_function
) {
  if (fx_output_get_sdr_transfer_function(scene_output->output) == transfer_function) {
    return true;
  }
  if (!fx_output_set_sdr_transfer_function(scene_output->output, transfer_function)) {
    return false;
  }
  fx_offscreen_buffers_invalidate_blend(scene_output->output);
  fx_renderer_clear_output_effect_buffers(scene_output->output);
  struct wlr_box output_box = {.x = scene_output->x, .y = scene_output->y};
  wlr_output_effective_resolution(scene_output->output, &output_box.width, &output_box.height);
  scene_output_mark_optimized_blur_dirty(&output_box, &scene_output->scene->tree.node, true, NULL);
  scene_output_damage_whole(scene_output);
  return true;
}

void wlr_scene_output_set_hdr_white_point(struct wlr_scene_output* scene_output, const float srgb_white[static 3]) {
  bool active = false;
  bool changed = false;
  for (size_t i = 0; i < 3; ++i) {
    assert(isfinite(srgb_white[i]) && srgb_white[i] >= 0.0f && srgb_white[i] <= 1.0f);
    active |= srgb_white[i] != 1.0f;
    changed |= scene_output->hdr_white_point[i] != srgb_white[i];
  }
  if (!changed) {
    scene_output_update_hdr_white_point_cursor(
        scene_output, scene_output->output->image_description, scene_output->output->enabled
    );
    return;
  }

  memcpy(scene_output->hdr_white_point, srgb_white, sizeof(scene_output->hdr_white_point));
  scene_output->hdr_white_point_active = active;
  scene_output->color_transform_dirty = true;
  scene_output_update_hdr_white_point_cursor(
      scene_output, scene_output->output->image_description, scene_output->output->enabled
  );
  scene_output_damage_whole(scene_output);
}

static bool scene_node_invisible(struct wlr_scene_node* node) {
  if (node->type == WLR_SCENE_NODE_TREE) {
    return true;
  } else if (node->type == WLR_SCENE_NODE_RECT) {
    struct wlr_scene_rect* rect = wlr_scene_rect_from_node(node);
    // TODO: Check if clipped region covers whole rect?
    return rect->color[3] == 0.f;
  } else if (node->type == WLR_SCENE_NODE_BORDER) {
    struct wlr_scene_border* border = wlr_scene_border_from_node(node);
    return (border->inner_width <= 0 || border->inner_color[3] == 0.f)
        && (border->outer_width <= 0 || border->outer_color[3] == 0.f);
  } else if (node->type == WLR_SCENE_NODE_BUFFER) {
    struct wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(node);

    return buffer->buffer == NULL && buffer->texture == NULL;
  } else if (node->type == WLR_SCENE_NODE_SHADOW) {
    struct wlr_scene_shadow* shadow = wlr_scene_shadow_from_node(node);

    return shadow->color[3] == 0.f;
  } else if (node->type == WLR_SCENE_NODE_BLUR) {
    struct wlr_scene_blur* blur = wlr_scene_blur_from_node(node);
    return blur->alpha <= 0.0f || blur->strength <= 0.0f;
  }

  return false;
}

struct render_list_constructor_data {
  struct wlr_box box;
  struct wl_array* render_list;
  bool cull_background;
  bool highlight_transparent_region;
  bool fractional_scale;
  const float* background_color;
  bool persistent_effects;
  // The scene's largest expand margin; 0 when no slot draws past its node.
  int effect_expand;
};

struct capture_policy {
  bool excluded;
  struct wl_list nodes;
};

struct capture_exclusion {
  struct wlr_addon addon;
  struct wlr_scene_node* node;
  struct capture_policy* policy;
  struct wl_list link;
};

bool umbrielfx_scene_has_capture_exclusion(struct wlr_scene* scene) {
  return scene->capture_policy_failed || scene->capture_protected_nodes > 0;
}

static void capture_policy_invalidate(struct wlr_scene* scene) {
  struct wlr_scene_output* output;
  wl_list_for_each(output, &scene->outputs, link) {
    if (output->output->renderer != NULL && wlr_renderer_is_fx(output->output->renderer)) {
      struct fx_renderer* renderer = fx_get_renderer(output->output->renderer);
      struct fx_framebuffer* buffer;
      wl_list_for_each(buffer, &renderer->buffers, link) {
        if (buffer->capture_policy_owner == output) {
          buffer->capture_protected = umbrielfx_scene_has_capture_exclusion(scene);
        }
      }
    }
    scene_reset_capture_histories(scene, output->output);
    output_effects_release_capture(output);
    scene_output_damage_whole(output);
  }
}

static void capture_exclusion_destroy(struct wlr_addon* addon) {
  struct capture_exclusion* exclusion = wl_container_of(addon, exclusion, addon);
  struct wlr_scene* scene = scene_node_get_root(exclusion->node);
  if (exclusion->policy->excluded) {
    assert(scene->capture_protected_nodes > 0);
    scene->capture_protected_nodes--;
  }
  wl_list_remove(&exclusion->link);
  if (wl_list_empty(&exclusion->policy->nodes)) {
    free(exclusion->policy);
  }
  wlr_addon_finish(addon);
  free(exclusion);
}

static const struct wlr_addon_interface capture_exclusion_impl = {
    .name = "capture_exclusion",
    .destroy = capture_exclusion_destroy,
};

static struct capture_exclusion* capture_exclusion_get(struct wlr_scene_node* node) {
  struct wlr_addon* addon = wlr_addon_find(&node->addons, &capture_exclusion_impl, &capture_exclusion_impl);
  if (addon == NULL) {
    return NULL;
  }
  struct capture_exclusion* exclusion = wl_container_of(addon, exclusion, addon);
  return exclusion;
}

static void capture_policy_move_counts(struct wlr_scene_node* node, struct wlr_scene* from, struct wlr_scene* to) {
  struct capture_exclusion* exclusion = capture_exclusion_get(node);
  if (exclusion != NULL && exclusion->policy->excluded) {
    assert(from->capture_protected_nodes > 0);
    from->capture_protected_nodes--;
    to->capture_protected_nodes++;
  }
  if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_node* child;
    wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) {
      capture_policy_move_counts(child, from, to);
    }
  }
}

static void capture_policy_reparent(struct wlr_scene_node* node, struct wlr_scene* from, struct wlr_scene* to) {
  if (from == to) {
    return;
  }
  capture_policy_move_counts(node, from, to);
  to->capture_policy_failed |= from->capture_policy_failed;
  capture_policy_invalidate(to);
}

static struct capture_exclusion* capture_exclusion_create(struct wlr_scene_node* node, struct capture_policy* policy) {
  struct capture_exclusion* exclusion = calloc(1, sizeof(*exclusion));
  if (exclusion == NULL) {
    goto failed;
  }
  if (policy == NULL) {
    policy = calloc(1, sizeof(*policy));
    if (policy == NULL) {
      free(exclusion);
      goto failed;
    }
    wl_list_init(&policy->nodes);
  }
  exclusion->node = node;
  exclusion->policy = policy;
  wl_list_insert(&policy->nodes, &exclusion->link);
  wlr_addon_init(&exclusion->addon, &node->addons, &capture_exclusion_impl, &capture_exclusion_impl);
  if (policy->excluded) {
    scene_node_get_root(node)->capture_protected_nodes++;
  }
  return exclusion;
failed:
  scene_node_get_root(node)->capture_policy_failed = true;
  capture_policy_invalidate(scene_node_get_root(node));
  return NULL;
}

bool umbrielfx_scene_node_set_capture_excluded(struct wlr_scene_node* node, bool excluded) {
  struct capture_exclusion* owner = capture_exclusion_get(node);
  if (owner == NULL) {
    owner = capture_exclusion_create(node, NULL);
    if (owner == NULL) {
      return false;
    }
  }
  if (owner->policy->excluded == excluded) {
    return true;
  }
  owner->policy->excluded = excluded;
  struct capture_exclusion* copy;
  wl_list_for_each(copy, &owner->policy->nodes, link) {
    struct wlr_scene* scene = scene_node_get_root(copy->node);
    if (excluded) {
      scene->capture_protected_nodes++;
    } else {
      assert(scene->capture_protected_nodes > 0);
      scene->capture_protected_nodes--;
    }
  }
  wl_list_for_each(copy, &owner->policy->nodes, link) { capture_policy_invalidate(scene_node_get_root(copy->node)); }
  return true;
}

bool umbrielfx_scene_node_share_capture_policy(struct wlr_scene_node* node, struct wlr_scene_node* source) {
  struct capture_exclusion* owner = NULL;
  for (struct wlr_scene_node* ancestor = source; ancestor != NULL;
       ancestor = ancestor->parent != NULL ? &ancestor->parent->node : NULL) {
    owner = capture_exclusion_get(ancestor);
    if (owner != NULL) {
      break;
    }
  }
  if (owner == NULL) {
    owner = capture_exclusion_create(source, NULL);
    if (owner == NULL) {
      scene_node_get_root(node)->capture_policy_failed = true;
      capture_policy_invalidate(scene_node_get_root(node));
      return false;
    }
  }
  struct capture_exclusion* previous = capture_exclusion_get(node);
  if (previous != NULL && previous->policy == owner->policy) {
    return true;
  }
  const bool was_excluded = previous != NULL && previous->policy->excluded;
  if (previous != NULL) {
    capture_exclusion_destroy(&previous->addon);
  }
  if (capture_exclusion_create(node, owner->policy) == NULL) {
    return false;
  }
  if (was_excluded != owner->policy->excluded) {
    capture_policy_invalidate(scene_node_get_root(node));
  }
  return true;
}

bool umbrielfx_scene_node_capture_excluded(struct wlr_scene_node* node) {
  struct animation_shadow* shadow = animation_shadow_get(node);
  if (shadow != NULL && shadow->source != NULL && umbrielfx_scene_node_capture_excluded(shadow->source)) {
    return true;
  }
  struct scene_light* light = scene_light_from_node(node);
  if (light != NULL && light->source != NULL && umbrielfx_scene_node_capture_excluded(light->source->node)) {
    return true;
  }
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    struct capture_exclusion* exclusion = capture_exclusion_get(node);
    if (exclusion != NULL && exclusion->policy->excluded) {
      return true;
    }
  }
  return false;
}

struct capture_list {
  struct wl_array entries;
  struct wlr_box box;
  bool failed;
};

bool umbrielfx_scene_buffer_captured(struct wlr_scene_buffer* buffer, struct wlr_scene_output* output) {
  return output->capture_exclusion_active && (buffer->capture_outputs & (UINT64_C(1) << output->index)) != 0;
}

static void reset_capture_outputs(struct wlr_scene_node* node, struct wlr_scene_output* output) {
  if (node->type == WLR_SCENE_NODE_BUFFER) {
    wlr_scene_buffer_from_node(node)->capture_outputs &= ~(UINT64_C(1) << output->index);
  } else if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_node* child;
    wl_list_for_each(child, &wlr_scene_tree_from_node(node)->children, link) { reset_capture_outputs(child, output); }
  }
}

// Draw every eligible node in stacking order. This deliberately
// trades capture overdraw for visibility independent of display occlusion.
static bool
capture_list_iterator(struct wlr_scene_node* node, int lx, int ly, const pixman_region32_t* clip, void* data) {
  struct capture_list* list = data;
  if (scene_node_invisible(node) || umbrielfx_scene_node_capture_excluded(node)) {
    return false;
  }
  pixman_region32_t* visible = calloc(1, sizeof(*visible));
  if (visible == NULL) {
    list->failed = true;
    return true;
  }
  int width, height;
  scene_node_get_size(node, &width, &height);
  pixman_region32_init_rect(visible, lx, ly, width, height);
  scene_presentation_region(node, visible, true);
  bool ok =
      pixman_region32_intersect_rect(visible, visible, list->box.x, list->box.y, list->box.width, list->box.height);
  if (clip != NULL) {
    ok = pixman_region32_intersect(visible, visible, clip) && ok;
  }
  if (!ok || pixman_region32_empty(visible)) {
    pixman_region32_fini(visible);
    free(visible);
    list->failed |= !ok;
    return !ok;
  }
  struct render_list_entry* entry = wl_array_add(&list->entries, sizeof(*entry));
  if (entry == NULL) {
    pixman_region32_fini(visible);
    free(visible);
    list->failed = true;
    return true;
  }
  *entry = (struct render_list_entry){.node = node, .x = lx, .y = ly, .capture_visible = visible};
  return false;
}

static bool node_in_drag_animation(struct wlr_scene_node* node) {
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    const struct scene_animation* animation = scene_animation_get(node);
    if (animation != NULL && animation->shaders[FX_SLOT_DRAG] != NULL) {
      return true;
    }
  }
  return false;
}

struct scene_blur_usage {
  bool has_consumer;
  bool has_live_consumer;
  bool has_optimized_consumer;
  bool has_partial_optimized;
  bool has_optimized_marker;
  bool has_dirty_optimized_marker;
};

static struct scene_blur_usage
scene_entries_classify_blur(struct wlr_scene* scene, const struct render_list_entry* entries, int count) {
  struct scene_blur_usage usage = {0};
  if (!is_scene_blur_enabled(&scene->blur_data)) {
    return usage;
  }
  for (int i = 0; i < count; ++i) {
    struct wlr_scene_node* node = entries[i].node;
    if (node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
      usage.has_optimized_marker = true;
      if (wlr_scene_optimized_blur_from_node(node)->dirty) {
        usage.has_dirty_optimized_marker = true;
      }
      continue;
    }
    if (node->type != WLR_SCENE_NODE_BLUR) {
      continue;
    }
    const struct wlr_scene_blur* blur = wlr_scene_blur_from_node(node);
    if (!scene_blur_node_effective(scene, blur, NULL)) {
      continue;
    }
    usage.has_consumer = true;
    if (!blur->should_only_blur_bottom_layer || node_in_drag_animation(node)) {
      usage.has_live_consumer = true;
    }
    if (blur->should_only_blur_bottom_layer) {
      usage.has_optimized_consumer = true;
      if (blur->strength < 1.0f) {
        usage.has_partial_optimized = true;
      }
    }
  }
  return usage;
}

static bool render_capture_exclusion(struct render_data* data, const struct wlr_scene_output_state_options* options) {
  struct capture_list list = {.box = data->logical};
  wl_array_init(&list.entries);
  scene_nodes_in_box(&data->output->scene->tree.node, &list.box, capture_list_iterator, &list);
  struct render_list_entry* entries = list.entries.data;
  const int count = list.entries.size / sizeof(*entries);
  struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  if (!list.failed
      && pass->fx_offscreen_buffers == NULL
      && !fx_render_pass_init_offscreen_buffers(data->render_pass, data->output->output)) {
    list.failed = true;
  }
  if (!list.failed) {
    const bool prev_has_blur = pass->has_blur;
    const bool prev_skip_no_blur = pass->skip_optimized_no_blur;
    const struct scene_blur_usage capture_blur = scene_entries_classify_blur(data->output->scene, entries, count);
    struct render_data capture = *data;
    capture.entries = entries;
    capture.entry_count = count;
    capture.has_optimized_blur_consumer = capture_blur.has_optimized_consumer;
    pass->has_blur = capture_blur.has_consumer;
    pass->skip_optimized_no_blur = !capture_blur.has_partial_optimized;
    render_workspace_scene(options, &capture);
    pass->has_blur = prev_has_blur;
    pass->skip_optimized_no_blur = prev_skip_no_blur;
    list.failed = pass->animation_failed;
  }
  for (int i = 0; i < count; ++i) {
    pixman_region32_fini(entries[i].capture_visible);
    free(entries[i].capture_visible);
  }
  wl_array_release(&list.entries);
  return !list.failed;
}

static bool scene_buffer_matches_background(struct wlr_scene_buffer* scene_buffer, const float background[static 4]) {
  if (!scene_buffer->is_single_pixel_buffer
      || scene_buffer->transfer_function != 0
      || scene_buffer->transfer_function_power > 0.0f
      || scene_buffer->decode_transform != NULL
      || scene_buffer->has_custom_primaries
      || scene_buffer->luminances.reference > 0.0f
      || scene_buffer->luminance_multiplier != 1.0f
      || scene_buffer->absolute_luminance
      || scene_buffer->opacity != 1.0
      || !fx_corner_radii_is_empty(&scene_buffer->corners)) {
    return false;
  }
  for (size_t i = 0; i < 4; i++) {
    float component = (float)scene_buffer->single_pixel_buffer_color[i] / (float)UINT32_MAX;
    if (component != background[i]) {
      return false;
    }
  }
  return true;
}

static bool scene_rect_matches_background(struct wlr_scene_rect* scene_rect, const float background[static 4]) {
  return background[3] == 1.f
      && memcmp(scene_rect->color, background, sizeof(scene_rect->color)) == 0
      && fx_corner_radii_is_empty(&scene_rect->corners)
      && fx_corner_radii_is_empty(&scene_rect->clipped_region.corners)
      && wlr_box_empty(&scene_rect->clipped_region.area);
}

static bool construct_render_list_iterator(
    struct wlr_scene_node* node, int lx, int ly, const pixman_region32_t* acc_clip, void* _data
) {
  struct render_list_constructor_data* data = _data;

  if (scene_node_invisible(node)) {
    return false;
  }

  bool cull_background = data->cull_background;
  if (cull_background && (node->type == WLR_SCENE_NODE_RECT || node->type == WLR_SCENE_NODE_BUFFER)) {
    // Conservative fractional occlusion leaves lower nodes drawing at the edges,
    // so a clear at the beginning of the pass cannot replace this node there.
    const struct scene_presentation presentation = scene_presentation_transform(node);
    cull_background = !presentation.active;
  }

  // The clear paints the scene's background color, so a rect that matches it
  // exactly renders nothing the clear would not. Skip it, and everything it
  // covers, except under fractional scale where the damage region is expanded
  // and the rect has to be drawn to cover the seam.
  if (node->type == WLR_SCENE_NODE_RECT
      && cull_background
      && (!data->fractional_scale || data->render_list->size == 0)
      && !(data->persistent_effects && effect_over_node(node) != NULL)) {
    struct wlr_scene_rect* rect = wlr_scene_rect_from_node(node);

    if (scene_rect_matches_background(rect, data->background_color)) {
      return false;
    }
  }

  // Same for a single-pixel buffer of that color
  if (node->type == WLR_SCENE_NODE_BUFFER
      && cull_background
      && (!data->fractional_scale || data->render_list->size == 0)
      && !(data->persistent_effects && effect_over_node(node) != NULL)) {
    struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(node);

    if (scene_buffer_matches_background(scene_buffer, data->background_color)) {
      return false;
    }
  }

  pixman_region32_t intersection;
  pixman_region32_init(&intersection);
  const int expand = data->effect_expand > 0 ? scene_node_effect_expand(node) : 0;
  if (expand > 0) {
    pixman_region32_t visible;
    pixman_region32_init(&visible);
    wlr_region_expand(&visible, &node->visible, expand);
    pixman_region32_intersect_rect(
        &intersection, &visible, data->box.x, data->box.y, data->box.width, data->box.height
    );
    pixman_region32_fini(&visible);
  } else {
    pixman_region32_intersect_rect(
        &intersection, &node->visible, data->box.x, data->box.y, data->box.width, data->box.height
    );
  }
  if (pixman_region32_empty(&intersection)) {
    pixman_region32_fini(&intersection);
    return false;
  }

  pixman_region32_fini(&intersection);

  struct render_list_entry* entry = wl_array_add(data->render_list, sizeof(*entry));
  if (!entry) {
    return false;
  }

  *entry = (struct render_list_entry){
      .node = node,
      .x = lx,
      .y = ly,
      .highlight_transparent_region = data->highlight_transparent_region,
  };

  return false;
}

static void scene_buffer_send_dmabuf_feedback(
    const struct wlr_scene* scene, struct wlr_scene_buffer* scene_buffer,
    const struct wlr_linux_dmabuf_feedback_v1_init_options* options
) {
  if (!scene->linux_dmabuf_v1) {
    return;
  }

  struct wlr_scene_surface* surface = wlr_scene_surface_try_from_buffer(scene_buffer);
  if (!surface) {
    return;
  }

  // compare to the previous options so that we don't send
  // duplicate feedback events.
  if (memcmp(options, &scene_buffer->prev_feedback_options, sizeof(*options)) == 0) {
    return;
  }

  scene_buffer->prev_feedback_options = *options;

  struct wlr_linux_dmabuf_feedback_v1 feedback = {0};
  if (!wlr_linux_dmabuf_feedback_v1_init_with_options(&feedback, options)) {
    return;
  }

  enum wl_output_transform preferred_buffer_transform = WL_OUTPUT_TRANSFORM_NORMAL;
  if (options->scanout_primary_output != NULL) {
    preferred_buffer_transform = options->scanout_primary_output->transform;
  }

  // TODO: also send wl_surface.preferred_buffer_transform when running with
  // pure software rendering
  wlr_surface_set_preferred_buffer_transform(surface->surface, preferred_buffer_transform);
  wlr_linux_dmabuf_v1_set_surface_feedback(scene->linux_dmabuf_v1, surface->surface, &feedback);

  wlr_linux_dmabuf_feedback_v1_finish(&feedback);
}

static bool color_management_is_scanout_allowed(
    const struct wlr_output_image_description* img_desc, const struct wlr_scene_buffer* buffer
) {
  if (buffer->luminance_multiplier != 1.0f
      || buffer->has_custom_primaries
      || buffer->luminances.reference > 0.0f
      || buffer->absolute_luminance
      || buffer->transfer_function_power > 0.0f
      || buffer->decode_transform != NULL) {
    return false;
  }

  // Disallow scanout if the output has colorimetry information but buffer
  // doesn't; allow it only if the output also lacks it.
  if (buffer->transfer_function == 0 && buffer->primaries == 0) {
    return img_desc == NULL;
  }

  // Untagged surfaces retain named sRGB primaries. Keep their SDR scanout
  // eligibility without treating them as explicitly tagged in the renderer.
  enum wlr_color_transfer_function transfer_function = buffer->transfer_function;
  if (transfer_function == 0) {
    transfer_function = WLR_COLOR_TRANSFER_FUNCTION_SRGB;
  }

  // If the output has colorimetry information, the buffer must match it for
  // direct scanout to be allowed.
  if (img_desc != NULL) {
    return img_desc->transfer_function == transfer_function && img_desc->primaries == buffer->primaries;
  }
  // If the output doesn't have an image description, only the implicit
  // sRGB color space can be scanned out without conversion.
  return transfer_function == WLR_COLOR_TRANSFER_FUNCTION_SRGB && buffer->primaries == WLR_COLOR_NAMED_PRIMARIES_SRGB;
}

enum scene_direct_scanout_result {
  // This scene node is not a candidate for scanout
  SCANOUT_INELIGIBLE,

  // This scene node is a candidate for scanout, but is currently
  // incompatible due to e.g. buffer mismatch, and if possible we'd like to
  // resolve this incompatibility.
  SCANOUT_CANDIDATE,

  // Scanout is successful.
  SCANOUT_SUCCESS,
};

static enum scene_direct_scanout_result scene_entry_try_direct_scanout(
    struct render_list_entry* entry, struct wlr_output_state* state, const struct render_data* data,
    enum wlr_scene_direct_scanout_status* status
) {
  struct wlr_scene_output* scene_output = data->output;
  struct wlr_scene_node* node = entry->node;

  const struct scene_presentation presentation = scene_presentation_transform(node);
  if (data->transient_effects || data->persistent_visible || presentation.active) {
    *status = WLR_SCENE_DIRECT_SCANOUT_EFFECTS;
    return SCANOUT_INELIGIBLE;
  }

  if (node->type != WLR_SCENE_NODE_BUFFER) {
    *status = WLR_SCENE_DIRECT_SCANOUT_NO_CANDIDATE;
    return SCANOUT_INELIGIBLE;
  }
  // Direct scanout bypasses node->visible, so a node cropped by an ancestor
  // tree clip has to be composited instead. A no-op clip leaves the visible
  // region covering the whole node, which stays eligible.
  struct wlr_box node_box = {.x = entry->x, .y = entry->y};
  scene_node_get_size(node, &node_box.width, &node_box.height);

  pixman_region32_t node_region;
  pixman_region32_init_rect(&node_region, node_box.x, node_box.y, node_box.width, node_box.height);
  bool fully_visible = pixman_region32_equal(&node_region, &node->visible);
  pixman_region32_fini(&node_region);
  if (!fully_visible) {
    *status = WLR_SCENE_DIRECT_SCANOUT_CROPPED;
    return SCANOUT_INELIGIBLE;
  }

  if (state->committed & (WLR_OUTPUT_STATE_MODE | WLR_OUTPUT_STATE_ENABLED | WLR_OUTPUT_STATE_RENDER_FORMAT)) {
    // Legacy DRM will explode if we try to modeset with a direct scanout buffer
    *status = WLR_SCENE_DIRECT_SCANOUT_MODESET;
    return SCANOUT_INELIGIBLE;
  }

  if (!wlr_output_is_direct_scanout_allowed(scene_output->output)) {
    // wlroots refuses for a render lock or a software cursor; the lock count tells them apart.
    *status = scene_output->output->attach_render_locks > 0 ? WLR_SCENE_DIRECT_SCANOUT_RENDER_LOCKED
                                                            : WLR_SCENE_DIRECT_SCANOUT_SOFTWARE_CURSOR;
    return SCANOUT_INELIGIBLE;
  }

  struct wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(node);
  if (buffer->buffer == NULL) {
    *status = WLR_SCENE_DIRECT_SCANOUT_NO_CANDIDATE;
    return SCANOUT_INELIGIBLE;
  }

  // The native size of the buffer after any transform is applied
  int default_width = buffer->buffer->width;
  int default_height = buffer->buffer->height;
  wlr_output_transform_coords(buffer->transform, &default_width, &default_height);
  struct wlr_fbox default_box = {
      .width = default_width,
      .height = default_height,
  };

  if (buffer->transform != data->transform) {
    *status = WLR_SCENE_DIRECT_SCANOUT_TRANSFORM;
    return SCANOUT_INELIGIBLE;
  }

  const struct wlr_output_image_description* img_desc = output_pending_image_description(scene_output->output, state);
  if (!color_management_is_scanout_allowed(img_desc, buffer)) {
    *status = WLR_SCENE_DIRECT_SCANOUT_COLOR;
    return SCANOUT_INELIGIBLE;
  }

  bool is_color_repr_none =
      buffer->color_encoding == WLR_COLOR_ENCODING_NONE && buffer->color_range == WLR_COLOR_RANGE_NONE;
  bool is_color_repr_identity_full =
      buffer->color_encoding == WLR_COLOR_ENCODING_IDENTITY && buffer->color_range == WLR_COLOR_RANGE_FULL;

  if (!(is_color_repr_none || is_color_repr_identity_full)) {
    *status = WLR_SCENE_DIRECT_SCANOUT_COLOR;
    return SCANOUT_INELIGIBLE;
  }

  // We want to ensure optimal buffer selection, but as direct-scanout can be enabled and disabled
  // on a frame-by-frame basis, we wait for a few frames to send the new format recommendations.
  // Maybe we should only send feedback in this case if tests fail.
  if (scene_output->dmabuf_feedback_debounce >= DMABUF_FEEDBACK_DEBOUNCE_FRAMES
      && buffer->primary_output == scene_output) {
    struct wlr_linux_dmabuf_feedback_v1_init_options options = {
        .main_renderer = scene_output->output->renderer,
        .scanout_primary_output = scene_output->output,
    };

    scene_buffer_send_dmabuf_feedback(scene_output->scene, buffer, &options);
  }

  struct wlr_output_state pending;
  wlr_output_state_init(&pending);
  if (!wlr_output_state_copy(&pending, state)) {
    *status = WLR_SCENE_DIRECT_SCANOUT_REJECTED;
    return SCANOUT_CANDIDATE;
  }

  if (!wlr_fbox_empty(&buffer->src_box) && !wlr_fbox_equal(&buffer->src_box, &default_box)) {
    pending.buffer_src_box = buffer->src_box;
  }

  // Translate the position from scene coordinates to output coordinates
  pending.buffer_dst_box.x = entry->x - scene_output->x;
  pending.buffer_dst_box.y = entry->y - scene_output->y;

  scene_node_get_size(node, &pending.buffer_dst_box.width, &pending.buffer_dst_box.height);
  transform_output_box(&pending.buffer_dst_box, data);

  struct wlr_buffer* wlr_buffer = buffer->buffer;
  struct wlr_client_buffer* client_buffer = wlr_client_buffer_get(wlr_buffer);
  if (client_buffer != NULL && client_buffer->source != NULL && client_buffer->source->n_locks > 0) {
    wlr_buffer = client_buffer->source;
  }

  wlr_output_state_set_buffer(&pending, wlr_buffer);
  if (buffer->wait_timeline != NULL) {
    wlr_output_state_set_wait_timeline(&pending, buffer->wait_timeline, buffer->wait_point);
  }

  if (scene_output->out_timeline) {
    scene_output->out_point++;
    wlr_output_state_set_signal_timeline(&pending, scene_output->out_timeline, scene_output->out_point);
  }

  if (!wlr_output_test_state(scene_output->output, &pending)) {
    wlr_output_state_finish(&pending);
    *status = WLR_SCENE_DIRECT_SCANOUT_REJECTED;
    return SCANOUT_CANDIDATE;
  }

  wlr_output_state_copy(state, &pending);
  wlr_output_state_finish(&pending);

  struct wlr_scene_output_sample_event sample_event = {
      .output = scene_output,
      .direct_scanout = true,
      .release_timeline = data->output->out_timeline,
      .release_point = data->output->out_point,
  };
  wl_signal_emit_mutable(&buffer->events.output_sample, &sample_event);
  *status = WLR_SCENE_DIRECT_SCANOUT_ACTIVE;
  return SCANOUT_SUCCESS;
}

bool wlr_scene_output_needs_frame(struct wlr_scene_output* scene_output) {
  return scene_output->output->needs_frame
      || !pixman_region32_empty(&scene_output->pending_commit_damage)
      || scene_output->gamma_lut_changed;
}

static bool apply_blur_region(
    struct wlr_scene_node* node, struct blur_data* blur_data, struct render_data* render_data,
    struct wlr_output_state* output_state, const pixman_region32_t* original_damage,
    pixman_region32_t* blur_padding_region
) {
  const int sample_size = blur_data_calc_size(blur_data);

  pixman_region32_t node_visible_region;
  pixman_region32_init(&node_visible_region);
  pixman_region32_copy(&node_visible_region, &node->visible);
  pixman_region32_translate(&node_visible_region, -render_data->output->x, -render_data->output->y);
  logical_to_buffer_coords(&node_visible_region, render_data, false);

  pixman_region32_t expanded_damage;
  pixman_region32_init(&expanded_damage);
  wlr_region_expand(&expanded_damage, original_damage, sample_size);

  pixman_region32_t intersection;
  pixman_region32_init(&intersection);
  struct wlr_output* output = render_data->output->output;
  if (pixman_region32_intersect(&intersection, &expanded_damage, &node_visible_region)) {
    pixman_region32_intersect_rect(&intersection, &intersection, 0, 0, output->width, output->height);
  }

  const bool touched = !pixman_region32_empty(&intersection);
  if (touched) {
    if (blur_padding_region == NULL) {
      // Dirty optimized blur only needs the backdrop redrawn under its damaged region.
      wlr_region_expand(&intersection, &intersection, sample_size);
      pixman_region32_intersect_rect(&intersection, &intersection, 0, 0, output->width, output->height);
    }
    // Expand the render damage to re-render surrounding blur nodes, and make
    // sure the backend knows about the new damage.
    pixman_region32_union(&render_data->damage, &render_data->damage, &intersection);
    output_state->committed |= WLR_OUTPUT_STATE_DAMAGE;
    pixman_region32_union(&output_state->damage, &output_state->damage, &intersection);
    if (blur_padding_region != NULL) {
      // Expand it once more to get the blur padding region
      // which is key for artifact removal :)
      wlr_region_expand(&intersection, &intersection, sample_size);
      // Don't re-add already added rectangles
      pixman_region32_subtract(&intersection, &intersection, blur_padding_region);
      pixman_region32_union(blur_padding_region, blur_padding_region, &intersection);
    }
  }

  pixman_region32_fini(&intersection);
  pixman_region32_fini(&expanded_damage);
  pixman_region32_fini(&node_visible_region);
  return touched;
}

bool wlr_scene_output_commit(
    struct wlr_scene_output* scene_output, const struct wlr_scene_output_state_options* options
) {
  if (!wlr_scene_output_needs_frame(scene_output)) {
    return true;
  }

  bool ok = false;
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  if (!wlr_scene_output_build_state(scene_output, &state, options)) {
    goto out;
  }

  ok = wlr_output_commit_state(scene_output->output, &state);
  if (!ok) {
    goto out;
  }

out:
  wlr_output_state_finish(&state);
  return ok;
}

static void scene_output_state_attempt_gamma(struct wlr_scene_output* scene_output, struct wlr_output_state* state) {
  if (!scene_output->gamma_lut_changed) {
    return;
  }

  struct wlr_output_state gamma_pending = {0};
  if (!wlr_output_state_copy(&gamma_pending, state)) {
    return;
  }

  wlr_output_state_set_color_transform(&gamma_pending, scene_output->gamma_lut_color_transform);
  scene_output->gamma_lut_changed = false;

  if (!wlr_output_test_state(scene_output->output, &gamma_pending)) {
    wlr_gamma_control_v1_send_failed_and_destroy(scene_output->gamma_lut);

    scene_output->gamma_lut = NULL;
    wlr_color_transform_unref(scene_output->gamma_lut_color_transform);
    scene_output->gamma_lut_color_transform = NULL;
    wlr_output_state_finish(&gamma_pending);
    return;
  }

  wlr_output_state_copy(state, &gamma_pending);
  wlr_output_state_finish(&gamma_pending);
}

static bool scene_output_combine_color_transforms(
    struct wlr_scene_output* scene_output, struct wlr_color_transform* supplied,
    const struct wlr_output_image_description* img_desc, struct wlr_color_transform* gamma_lut
) {
  bool result = false;
  struct wlr_color_transform* color_matrix = NULL;
  struct wlr_color_transform* inv_eotf = NULL;
  struct wlr_color_transform* user_gamma = NULL;

  if (img_desc != NULL) {
    assert(supplied == NULL);
    struct wlr_color_primaries primaries_srgb;
    wlr_color_primaries_from_named(&primaries_srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);
    struct wlr_color_primaries primaries;
    wlr_color_primaries_from_named(&primaries, img_desc->primaries);
    float matrix[9];
    wlr_color_primaries_transform_absolute_colorimetric(&primaries_srgb, &primaries, matrix);
    if (scene_output_hdr_white_point_active(scene_output, img_desc)) {
      float white_point_matrix[9];
      color_transform_sdr_white_point_matrix(white_point_matrix, scene_output->hdr_white_point);
      wlr_matrix_multiply(matrix, matrix, white_point_matrix);
    }

    struct wlr_color_luminances srgb_lum, dst_lum;
    wlr_color_transfer_function_get_default_luminance(WLR_COLOR_TRANSFER_FUNCTION_SRGB, &srgb_lum);
    wlr_color_transfer_function_get_default_luminance(img_desc->transfer_function, &dst_lum);
    if (img_desc->transfer_function == WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ && scene_output->sdr_white_level > 0.0f) {
      dst_lum.reference = scene_output->sdr_white_level;
    }
    float luminance_multiplier = get_luminance_multiplier(&srgb_lum, &dst_lum);
    for (int i = 0; i < 9; ++i) {
      matrix[i] *= luminance_multiplier;
    }

    color_matrix = wlr_color_transform_init_matrix(matrix);
    inv_eotf = wlr_color_transform_init_linear_to_inverse_eotf(img_desc->transfer_function);
    if (color_matrix == NULL || inv_eotf == NULL) {
      goto cleanup_transforms;
    }
  } else if (supplied != NULL) {
    inv_eotf = wlr_color_transform_ref(supplied);
  } else if (gamma_lut != NULL) {
    // A software gamma LUT consumes encoded sRGB. Ordinary SDR composition
    // keeps its encoded blending path when no output transform is needed.
    inv_eotf = wlr_color_transform_init_linear_to_inverse_eotf(WLR_COLOR_TRANSFER_FUNCTION_SRGB);
    if (inv_eotf == NULL) {
      goto cleanup_transforms;
    }
  }

  if (gamma_lut != NULL) {
    user_gamma = wlr_color_transform_ref(gamma_lut);
  }

  struct wlr_color_transform* combined;
  struct wlr_color_transform* transforms[] = {
      color_matrix,
      inv_eotf,
      user_gamma,
  };
  const size_t transforms_len = sizeof(transforms) / sizeof(transforms[0]);
  if (!color_transform_compose(&combined, transforms, transforms_len)) {
    goto cleanup_transforms;
  }

  wlr_color_transform_unref(scene_output->prev_gamma_lut_color_transform);
  scene_output->prev_gamma_lut_color_transform = gamma_lut ? wlr_color_transform_ref(gamma_lut) : NULL;
  wlr_color_transform_unref(scene_output->prev_supplied_color_transform);
  scene_output->prev_supplied_color_transform = supplied ? wlr_color_transform_ref(supplied) : NULL;
  wlr_color_transform_unref(scene_output->combined_color_transform);
  scene_output->combined_color_transform = combined;
  scene_output->color_transform_dirty = false;

  result = true;

cleanup_transforms:
  wlr_color_transform_unref(color_matrix);
  wlr_color_transform_unref(inv_eotf);
  wlr_color_transform_unref(user_gamma);
  return result;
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
static bool
animation_effect_box(struct scene_animation* animation, const struct render_data* data, struct wlr_box* box) {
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
  return effect_buffer_box(box, data);
}

// Adds `box` to `damage` when the region touches it without covering it.
// Returns true only on real growth.
static bool damage_grow_to_box(
    struct wlr_scene_output* scene_output, pixman_region32_t* damage, const struct wlr_box* box, bool commit
) {
  pixman_box32_t rect = {.x1 = box->x, .y1 = box->y, .x2 = box->x + box->width, .y2 = box->y + box->height};
  if (pixman_region32_contains_rectangle(damage, &rect) != PIXMAN_REGION_PART) {
    return false; // untouched, or already covered
  }
  pixman_region32_union_rect(damage, damage, box->x, box->y, box->width, box->height);
  if (commit) {
    scene_output_damage_box_quiet(scene_output, box);
  }
  return true;
}

// Grows `damage` to cover every persistent effect box and output effect box
// it touches, and repeats until nothing grows: covering one box can reach
// another. A program may read any texel of its box, and its input only holds
// this frame's pixels where they were damaged. With `commit` the growth also
// reaches the damage ring and the commit damage.
static bool expand_damage_to_effects(
    struct wlr_scene_output* scene_output, struct scene_effects* effects,
    const struct scene_output_effects* output_effects, const struct render_data* data, pixman_region32_t* damage,
    bool commit
) {
  const bool box_effects = effects != NULL && (effects->persistent > 0 || effects->bounded > 0);
  if (!box_effects && !output_effects_active(output_effects)) {
    return false;
  }
  struct wlr_box screen_box = {0}, cursor_box = {0};
  if (output_effects != NULL && output_effects->screen != NULL) {
    screen_box = (struct wlr_box){.width = data->logical.width, .height = data->logical.height};
    effect_buffer_box(&screen_box, data);
  }
  if (output_effects != NULL && output_effects->cursor != NULL && output_effects->pointer_visible) {
    cursor_box = output_effects_cursor_box(output_effects, data->logical.width, data->logical.height);
    effect_buffer_box(&cursor_box, data);
  }
  bool grew_any = false;
  bool grew;
  do {
    grew = false;
    if (box_effects) {
      struct scene_animation* animation;
      wl_list_for_each(animation, &effects->animations, link) {
        struct wlr_box box;
        if (animation->full_damage_box && animation_effect_box(animation, data, &box)) {
          grew |= damage_grow_to_box(scene_output, damage, &box, commit);
        }
      }
    }
    if (!wlr_box_empty(&screen_box)) {
      grew |= damage_grow_to_box(scene_output, damage, &screen_box, commit);
    }
    if (!wlr_box_empty(&cursor_box)) {
      grew |= damage_grow_to_box(scene_output, damage, &cursor_box, commit);
    }
    grew_any |= grew;
  } while (grew);
  return grew_any;
}

static void render_background(
    struct wlr_render_pass* render_pass, const struct wlr_scene* scene, const struct wlr_buffer* buffer,
    const pixman_region32_t* clip, enum wlr_render_blend_mode blend_mode
) {
  wlr_render_pass_add_rect(
      render_pass,
      &(struct wlr_render_rect_options){
          .box = {.width = buffer->width, .height = buffer->height},
          .color =
              {
                  .r = scene->background_color[0],
                  .g = scene->background_color[1],
                  .b = scene->background_color[2],
                  .a = scene->background_color[3],
              },
          .blend_mode = blend_mode,
          .clip = clip,
      }
  );
}

static void rebuild_render_list(
    struct wlr_scene_node* root, struct wlr_box* walk_box, struct render_list_constructor_data* list_con,
    struct render_data* render_data
) {
  list_con->render_list->size = 0;
  scene_nodes_in_box(root, walk_box, construct_render_list_iterator, list_con);
  array_realloc(list_con->render_list, list_con->render_list->size);
  render_data->entries = list_con->render_list->data;
  render_data->entry_count = list_con->render_list->size / sizeof(*render_data->entries);
}

static bool
capture_blur_iterator(struct wlr_scene_node* node, int lx, int ly, const pixman_region32_t* clip, void* data) {
  return node->type == WLR_SCENE_NODE_BLUR && !umbrielfx_scene_node_capture_excluded(node);
}

static bool capture_list_has_blur(struct wlr_scene_output* scene_output, struct wlr_box box) {
  return scene_nodes_in_box(&scene_output->scene->tree.node, &box, capture_blur_iterator, NULL);
}

static bool blur_samples_composition(
    struct wlr_scene_output* scene_output, struct wlr_buffer* buffer, const struct scene_blur_usage* usage, bool linear,
    bool reads_composition
) {
  if (usage->has_live_consumer) {
    return true;
  }
  if (!usage->has_optimized_marker && !usage->has_optimized_consumer) {
    return false;
  }
  if (usage->has_dirty_optimized_marker && usage->has_optimized_consumer) {
    return true;
  }
  return linear
      || reads_composition
      || !fx_renderer_sdr_direct_matches_composition(buffer)
      || (usage->has_optimized_consumer
          && !fx_renderer_optimized_blur_ready(scene_output->output, buffer, usage->has_partial_optimized));
}

// A bottom-layer blur skips live drawing and saved-pixel compensation only when the
// optimized cache matches the active target (and its unblurred copy exists for partial strength).
static bool blur_defers_to_optimized(
    struct wlr_scene_blur* blur, const struct render_data* data, const struct fx_gles_render_pass* pass,
    bool optimized_ready, bool optimized_no_blur_ready
) {
  if (!blur->should_only_blur_bottom_layer || !optimized_ready) {
    return false;
  }
  if (blur->strength < 1.0f && !optimized_no_blur_ready) {
    return false;
  }
  return !blur_node_in_suboutput_capture(&blur->node, data, pass);
}

static bool scene_blur_is_live(
    struct wlr_scene* scene, struct wlr_scene_node* node, const struct render_data* data,
    const struct fx_gles_render_pass* pass, bool optimized_ready, bool optimized_no_blur_ready,
    struct blur_data* effective, bool* used_optimized
) {
  struct wlr_scene_blur* blur_node = wlr_scene_blur_from_node(node);
  if (!scene_blur_node_effective(scene, blur_node, effective)) {
    return false;
  }
  if (blur_defers_to_optimized(blur_node, data, pass, optimized_ready, optimized_no_blur_ready)) {
    if (used_optimized != NULL) {
      *used_optimized = true;
    }
    return false;
  }
  return true;
}

static bool scene_output_build_state(
    struct wlr_scene_output* scene_output, struct wlr_output_state* state,
    const struct wlr_scene_output_state_options* options
) {
  struct wlr_scene_output_state_options default_options = {0};
  if (!options) {
    options = &default_options;
  }
  scene_output->capture_exclusion_active = options->capture_exclusion;
  if (options->capture_exclusion) {
    reset_capture_outputs(&scene_output->scene->tree.node, scene_output);
  }
  struct wlr_scene_timer* timer = options->timer;
  struct timespec start_time;
  if (timer) {
    clock_gettime(CLOCK_MONOTONIC, &start_time);
    wlr_scene_timer_finish(timer);
    *timer = (struct wlr_scene_timer){0};
  }

  if ((state->committed & WLR_OUTPUT_STATE_ENABLED) && !state->enabled) {
    // if the state is being disabled, do nothing.
    return true;
  }

  struct wlr_output* output = scene_output->output;
  enum wlr_scene_debug_damage_option debug_damage = scene_output->scene->debug_damage_option;
  struct scene_effects* effects = scene_effects_get(scene_output->scene, false);
  const bool transient_effects = effects != NULL && effects->transient > 0;
  const bool persistent_effects = effects != NULL && effects->persistent > 0;
  const bool bounded_effects = effects != NULL && effects->bounded > 0;

  // A pending output description can switch between linear and encoded
  // composition. Repaint before reusing a swapchain buffer from the old path.
  if (state->committed & WLR_OUTPUT_STATE_IMAGE_DESCRIPTION) {
    scene_output_damage_whole(scene_output);
  }

  struct wlr_color_transform* gamma_lut = NULL;
  // The DRM gamma capability query takes modeset locks. Only query when a
  // shader gamma transform could actually be applied.
  if (scene_output->gamma_lut_color_transform != NULL
      && output->renderer->features.output_color_transform
      && wlr_output_get_gamma_size(output) == 0) {
    gamma_lut = scene_output->gamma_lut_color_transform;
  }
  const bool render_gamma_lut = gamma_lut != NULL;
  if (gamma_lut != scene_output->prev_gamma_lut_color_transform) {
    scene_output_damage_whole(scene_output);
  }

  struct render_data render_data = {
      .transform = output->transform,
      .scale = output->scale,
      .logical = {.x = scene_output->x, .y = scene_output->y},
      .output = scene_output,
      .hdr = output_pending_image_description(output, state) != NULL
          && output_pending_image_description(output, state)->transfer_function
              == WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ,
      .effects = effects,
      .transient_effects = transient_effects,
  };

  int resolution_width, resolution_height;
  output_pending_resolution(output, state, &resolution_width, &resolution_height);

  if (state->committed & WLR_OUTPUT_STATE_TRANSFORM) {
    if (render_data.transform != state->transform) {
      scene_output_damage_whole(scene_output);
    }

    render_data.transform = state->transform;
  }

  if (state->committed & WLR_OUTPUT_STATE_SCALE) {
    if (render_data.scale != state->scale) {
      scene_output_damage_whole(scene_output);
    }

    render_data.scale = state->scale;
  }

  render_data.trans_width = resolution_width;
  render_data.trans_height = resolution_height;
  wlr_output_transform_coords(render_data.transform, &render_data.trans_width, &render_data.trans_height);

  render_data.logical.width = render_data.trans_width / render_data.scale;
  render_data.logical.height = render_data.trans_height / render_data.scale;

  struct render_list_constructor_data list_con = {
      .box = render_data.logical,
      .render_list = &scene_output->render_list,
      // Blur can repaint pixels behind a clear-colored node. Keep that node
      // in the draw list so it covers the blurred backdrop again afterwards.
      .cull_background = scene_output->scene->calculate_visibility
          && !transient_effects
          && !is_scene_blur_enabled(&scene_output->scene->blur_data),
      .highlight_transparent_region = scene_output->scene->highlight_transparent_region,
      .fractional_scale = floor(render_data.scale) != render_data.scale,
      .background_color = scene_output->scene->background_color,
      .persistent_effects = persistent_effects || bounded_effects,
      .effect_expand = scene_effects_max_expand(effects),
  };
  // A leaf whose own box misses the output can still reach it with an expand margin; the iterator tests each leaf's
  // expanded visible region against the output box itself.
  struct wlr_box list_walk_box = list_con.box;
  list_walk_box.x -= list_con.effect_expand;
  list_walk_box.y -= list_con.effect_expand;
  list_walk_box.width += 2 * list_con.effect_expand;
  list_walk_box.height += 2 * list_con.effect_expand;

  {
    TRACY_ZONE_START_N("render list");
    rebuild_render_list(&scene_output->scene->tree.node, &list_walk_box, &list_con, &render_data);
    TRACY_WHEN_CONNECTED(TRACY_ZONE_TEXT_f("%s %d", output->name, render_data.entry_count);)
    TRACY_ZONE_END;
  }

  struct render_list_entry* list_data = render_data.entries;
  int list_len = render_data.entry_count;

  struct fx_offscreen_buffers* fbos = fx_offscreen_buffers_lookup(output);
  const bool capture_exclusion = options->capture_exclusion;
  struct scene_blur_usage blur_usage = scene_entries_classify_blur(scene_output->scene, list_data, list_len);
  const bool has_optimized_blur = fbos != NULL && fbos->optimized_blur_buffer != NULL && fbos->optimized_blur_valid;
  const bool has_optimized_no_blur = fbos != NULL && fbos->optimized_no_blur_buffer != NULL;
  const bool need_optimized_uncull = blur_usage.has_optimized_consumer
      && (!has_optimized_blur || (blur_usage.has_partial_optimized && !has_optimized_no_blur));
  struct wlr_box rebuild_box = {0};
  const bool rebuild_optimized_blur = need_optimized_uncull
      && scene_output_mark_optimized_blur_dirty(
                                          &render_data.logical, &scene_output->scene->tree.node, false, &rebuild_box
      );
  if (rebuild_optimized_blur) {
    // Un-cull backdrop nodes beneath the settled or evicted optimized blur
    // before building the render list so this frame captures the needed backdrop.
    const int pad = render_data.scale > 0.0f
        ? (int)ceilf((float)blur_data_calc_size(&scene_output->scene->blur_data) / render_data.scale)
        : 0;
    rebuild_box.x -= pad;
    rebuild_box.y -= pad;
    rebuild_box.width += 2 * pad;
    rebuild_box.height += 2 * pad;
    if (!wlr_box_intersection(&rebuild_box, &rebuild_box, &render_data.logical)) {
      rebuild_box = render_data.logical;
    }
    pixman_region32_t logical_region;
    pixman_region32_init_rect(&logical_region, rebuild_box.x, rebuild_box.y, rebuild_box.width, rebuild_box.height);
    scene_update_region(scene_output->scene, &logical_region);
    pixman_region32_fini(&logical_region);

    rebuild_render_list(&scene_output->scene->tree.node, &list_walk_box, &list_con, &render_data);
    list_data = render_data.entries;
    list_len = render_data.entry_count;
    blur_usage.has_dirty_optimized_marker = true;
  }
  render_data.has_optimized_blur_consumer = blur_usage.has_optimized_consumer;

  if (!capture_exclusion
      && fx_offscreen_buffers_age_optimized_blur(
          fbos, blur_usage.has_optimized_consumer, blur_usage.has_partial_optimized, 2
      )) {
    scene_output_mark_optimized_blur_dirty(&render_data.logical, &scene_output->scene->tree.node, false, NULL);
  }

  // Looked up only with scene effects, output slots, or a pending capture; otherwise
  // there is nothing to draw, save, or release.
  const bool capture_pending = options->effect_capture_pending || capture_exclusion;
  struct scene_output_effects* output_effects =
      effects != NULL || capture_pending || scene_output->output_effects_configured
      ? scene_output_effects_get(scene_output, false)
      : NULL;

  if (output_effects != NULL) {
    memcpy(render_data.audio, output_effects->audio, sizeof(render_data.audio));
  }

  // Only a visible in-place slot makes a pending capture differ from the display.
  bool in_place_visible = false;
  render_data.persistent_visible = false;
  if (persistent_effects) {
    for (int i = 0; i < list_len; i++) {
      struct scene_animation* animation = effect_over_node(list_data[i].node);
      if (animation == NULL || !animation->persistent) {
        continue;
      }
      render_data.persistent_visible = true;
      in_place_visible = animation->in_place;
      if (in_place_visible || !capture_pending) {
        break;
      }
    }
  }
  if (output_effects_active(output_effects)) {
    render_data.persistent_visible = true;
    in_place_visible = true;
  }
  if (bounded_effects && !render_data.transient_effects) {
    for (int i = 0; i < list_len; i++) {
      const struct scene_animation* animation = effect_over_node(list_data[i].node);
      if (animation != NULL && animation->bounded) {
        render_data.transient_effects = true;
        break;
      }
    }
  }

  bool capture_unavailable = capture_exclusion && scene_output->scene->capture_policy_failed;
  render_data.capture_exclusion = capture_exclusion;
  bool unfiltered_pass = !capture_unavailable
      && (capture_exclusion
          || (capture_pending && in_place_visible && (output_effects == NULL || !output_effects->in_capture)));
  if (unfiltered_pass && output_effects == NULL) {
    output_effects = scene_output_effects_get(scene_output, true);
    unfiltered_pass = output_effects != NULL;
    capture_unavailable |= capture_exclusion && !unfiltered_pass;
  }
  if (output_effects != NULL) {
    if (output_effects->capture_was_pending && !capture_pending) {
      // The capture ended: its histories and buffers go with it.
      scene_reset_capture_histories(scene_output->scene, output);
      output_effects_release_capture(scene_output);
    }
    output_effects->capture_was_pending = capture_pending;
  }
  if (unfiltered_pass) {
    // The display composition redraws everything the unfiltered one drew.
    scene_output_damage_whole(scene_output);
  }

  if (debug_damage == WLR_SCENE_DEBUG_DAMAGE_RERENDER || transient_effects) {
    scene_output_damage_whole(scene_output);
  }

  struct timespec now;
  if (debug_damage == WLR_SCENE_DEBUG_DAMAGE_HIGHLIGHT) {
    struct wl_list* regions = &scene_output->damage_highlight_regions;
    clock_gettime(CLOCK_MONOTONIC, &now);

    // add the current frame's damage if there is damage
    if (!pixman_region32_empty(&scene_output->damage_ring.current)) {
      struct highlight_region* current_damage = calloc(1, sizeof(*current_damage));
      if (current_damage) {
        pixman_region32_init(&current_damage->region);
        pixman_region32_copy(&current_damage->region, &scene_output->damage_ring.current);
        current_damage->when = now;
        wl_list_insert(regions, &current_damage->link);
      }
    }

    pixman_region32_t acc_damage;
    pixman_region32_init(&acc_damage);
    struct highlight_region *damage, *tmp_damage;
    wl_list_for_each_safe(damage, tmp_damage, regions, link) {
      // remove overlapping damage regions
      pixman_region32_subtract(&damage->region, &damage->region, &acc_damage);
      pixman_region32_union(&acc_damage, &acc_damage, &damage->region);

      // if this damage is too old or has nothing in it, get rid of it
      struct timespec time_diff;
      timespec_sub(&time_diff, &now, &damage->when);
      if (timespec_to_msec(&time_diff) >= HIGHLIGHT_DAMAGE_FADEOUT_TIME || pixman_region32_empty(&damage->region)) {
        highlight_region_destroy(damage);
      }
    }

    scene_output_damage(scene_output, &acc_damage);
    pixman_region32_fini(&acc_damage);
  }

  expand_damage_to_effects(
      scene_output, effects, output_effects, &render_data, &scene_output->pending_commit_damage, true
  );
  wlr_output_state_set_damage(state, &scene_output->pending_commit_damage);

  // We only want to try direct scanout if:
  // - There is only one entry in the render list
  // - There are no color transforms that need to be applied
  // - Damage highlight debugging is not enabled
  enum scene_direct_scanout_result scanout_result = SCANOUT_INELIGIBLE;
  enum wlr_scene_direct_scanout_status scanout_status;
  // The policy comes first: an output with scanout turned off reports that, whatever else is on screen.
  if (!scene_output->scene->direct_scanout || !scene_output->direct_scanout_enabled) {
    scanout_status = WLR_SCENE_DIRECT_SCANOUT_DISABLED;
  } else if (options->capture_sdr || options->capture_exclusion) {
    scanout_status = WLR_SCENE_DIRECT_SCANOUT_CAPTURE;
  } else if (
      options->color_transform != NULL
      || render_gamma_lut
      || scene_output_hdr_white_point_active(scene_output, output_pending_image_description(output, state))
  ) {
    scanout_status = WLR_SCENE_DIRECT_SCANOUT_COLOR;
  } else if (list_len == 0) {
    scanout_status = WLR_SCENE_DIRECT_SCANOUT_NO_CANDIDATE;
  } else if (list_len > 1) {
    scanout_status = WLR_SCENE_DIRECT_SCANOUT_COMPOSITED;
  } else if (debug_damage == WLR_SCENE_DEBUG_DAMAGE_HIGHLIGHT) {
    scanout_status = WLR_SCENE_DIRECT_SCANOUT_DEBUG_DAMAGE;
  } else {
    scanout_result = scene_entry_try_direct_scanout(&list_data[0], state, &render_data, &scanout_status);
  }
  scene_output->direct_scanout_status = scanout_status;
  scene_output->direct_scanout_buffer =
      scanout_result == SCANOUT_SUCCESS ? wlr_scene_buffer_from_node(list_data[0].node) : NULL;

  if (scanout_result == SCANOUT_INELIGIBLE) {
    if (scene_output->dmabuf_feedback_debounce > 0) {
      // We cannot scan out, so count down towards sending composition dmabuf feedback
      scene_output->dmabuf_feedback_debounce--;
    }
  } else if (scene_output->dmabuf_feedback_debounce < DMABUF_FEEDBACK_DEBOUNCE_FRAMES) {
    // We either want to scan out or successfully scanned out, so count up towards sending
    // scanout dmabuf feedback
    scene_output->dmabuf_feedback_debounce++;
  }

  bool scanout = scanout_result == SCANOUT_SUCCESS;
  if (scene_output->prev_scanout != scanout) {
    scene_output->prev_scanout = scanout;
    wlr_log(WLR_DEBUG, "Direct scan-out %s", scanout ? "enabled" : "disabled");
  }

  if (scanout) {
    if (wlr_renderer_is_fx(output->renderer)) {
      // The shared blend target did not receive the scanned-out frame.
      fx_offscreen_buffers_invalidate_blend(output);
      struct fx_offscreen_buffers* fbos = fx_offscreen_buffers_lookup(output);
      if (fbos != NULL) {
        fx_scratch_end_frame(fbos, FX_SCRATCH_IDLE_FRAME_LIMIT);
        fx_offscreen_buffers_age_optimized_blur(fbos, false, false, FX_OFFSCREEN_IDLE_FRAME_LIMIT);
      }
    }
    scene_output_state_attempt_gamma(scene_output, state);

    if (timer) {
      struct timespec end_time, duration;
      clock_gettime(CLOCK_MONOTONIC, &end_time);
      timespec_sub(&duration, &end_time, &start_time);
      timer->pre_render_duration = timespec_to_nsec(&duration);
    }

    TRACY_MARK_FRAME;
    return true;
  }

  struct wlr_swapchain* swapchain = options->swapchain;
  if (!swapchain) {
    if (!wlr_output_configure_primary_swapchain(output, state, &output->swapchain)) {
      TRACY_MARK_FRAME;
      return false;
    }

    swapchain = output->swapchain;
  }

  struct wlr_buffer* buffer = wlr_swapchain_acquire(swapchain);
  if (buffer == NULL) {
    TRACY_MARK_FRAME;
    return false;
  }

  assert(buffer->width == resolution_width && buffer->height == resolution_height);
  if (wlr_renderer_is_fx(output->renderer)) {
    fx_renderer_set_allocator(output->renderer, output->allocator);
  }

  if (timer) {
    timer->render_timer = wlr_render_timer_create(output->renderer);

    struct timespec end_time, duration;
    clock_gettime(CLOCK_MONOTONIC, &end_time);
    timespec_sub(&duration, &end_time, &start_time);
    timer->pre_render_duration = timespec_to_nsec(&duration);
  }

  if (gamma_lut != scene_output->prev_gamma_lut_color_transform
      || scene_output->prev_supplied_color_transform != options->color_transform
      || scene_output->color_transform_dirty
      || (state->committed & WLR_OUTPUT_STATE_IMAGE_DESCRIPTION)) {
    const struct wlr_output_image_description* output_description = output_pending_image_description(output, state);
    if (!scene_output_combine_color_transforms(scene_output, options->color_transform, output_description, gamma_lut)) {
      wlr_buffer_unlock(buffer);
      return false;
    }
  }

  scene_output->in_point++;
  const struct wlr_buffer_pass_options pass_options = {
      .timer = timer ? timer->render_timer : NULL,
      .color_transform = scene_output->combined_color_transform,
      .signal_timeline = scene_output->in_timeline,
      .signal_point = scene_output->in_point,
  };

  const bool blur_composition = wlr_renderer_is_fx(output->renderer)
      && is_scene_blur_enabled(&scene_output->scene->blur_data)
      && (blur_samples_composition(
              scene_output, buffer, &blur_usage, pass_options.color_transform != NULL,
              unfiltered_pass || render_data.transient_effects || render_data.persistent_visible
          )
          || (unfiltered_pass && capture_exclusion && capture_list_has_blur(scene_output, render_data.logical)));

  struct wlr_render_pass* render_pass;
  if (wlr_renderer_is_fx(output->renderer)) {
    render_pass = blur_composition ? fx_renderer_begin_offscreen_output_buffer_pass(output, buffer, &pass_options)
                                   : fx_renderer_begin_output_buffer_pass(output, buffer, &pass_options);
  } else {
    render_pass = wlr_renderer_begin_buffer_pass(output->renderer, buffer, &pass_options);
  }

  if (render_pass == NULL) {
    wlr_buffer_unlock(buffer);

    TRACY_MARK_FRAME;
    return false;
  }

  render_data.render_pass = render_pass;

  pixman_region32_init(&render_data.damage);
  wlr_damage_ring_rotate_buffer(&scene_output->damage_ring, buffer, &render_data.damage);
  expand_damage_to_effects(scene_output, effects, output_effects, &render_data, &render_data.damage, false);

  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(render_pass);
  fx_pass->require_animation_success = options->require_animation_success || options->workspace_from != NULL;
  if (fx_pass->require_animation_success) {
    // Discard errors predating this composition; only this frame may reject it.
    while (glGetError() != GL_NO_ERROR) {
    }
  }
  fx_pass->skip_optimized_no_blur = !blur_usage.has_partial_optimized;
  const bool track_blur_damage = blur_usage.has_consumer;
  pixman_region32_t original_damage;
  if (track_blur_damage) {
    pixman_region32_init(&original_damage);
    pixman_region32_copy(&original_damage, &render_data.damage);
  }
  if (fx_pass->needs_full_damage) {
    pixman_region32_t full_damage;
    pixman_region32_init_rect(&full_damage, 0, 0, buffer->width, buffer->height);
    pixman_region32_union(&render_data.damage, &render_data.damage, &full_damage);
    if (track_blur_damage) {
      pixman_region32_copy(&original_damage, &render_data.damage);
    }
    wlr_output_state_set_damage(state, &full_damage);
    pixman_region32_fini(&full_damage);
  } else if (rebuild_optimized_blur) {
    pixman_region32_t opt_damage;
    pixman_region32_init_rect(
        &opt_damage, rebuild_box.x - scene_output->x, rebuild_box.y - scene_output->y, rebuild_box.width,
        rebuild_box.height
    );
    logical_to_buffer_coords(&opt_damage, &render_data, true);
    pixman_region32_intersect_rect(&opt_damage, &opt_damage, 0, 0, buffer->width, buffer->height);
    pixman_region32_union(&render_data.damage, &render_data.damage, &opt_damage);
    pixman_region32_fini(&opt_damage);
  }
  fx_pass->output_buffer->capture_sdr = options->capture_sdr && fx_pass->has_color_transform;
  bool should_compensate_blur = false;
  bool optimized_ready = blur_usage.has_optimized_consumer && fx_render_pass_has_usable_optimized_blur(fx_pass, fbos);
  bool optimized_no_blur_ready = optimized_ready && fbos != NULL && fbos->optimized_no_blur_buffer != NULL;
  if (track_blur_damage && pixman_region32_not_empty(&render_data.damage)) {
    // Blur artifact prevention
    // Note: Supports individual blur node blur_data
    // Only compensate for blur artifacts when the damage doesn't span
    // the whole output
    const pixman_box32_t output_box = {
        .x1 = 0,
        .y1 = 0,
        .x2 = buffer->width,
        .y2 = buffer->height,
    };
    const bool full_damage = pixman_region32_contains_rectangle(&original_damage, &output_box) == PIXMAN_REGION_IN;

    // The extra region we copy and paste onto the framebuffer after render
    // for artifact removal
    pixman_region32_t blur_padding_region;
    pixman_region32_init(&blur_padding_region);

    // Check if the original damage expanded by the to-be-rendered blur
    // nodes sampling size intersects with said nodes visible region. The
    // intersection gets expanded once more which becomes the region to be
    // copied before render and pasted onto the framebuffer after render
    // (the region where artifacts will be visible). This method fixes blur
    // nodes not updating properly when nearby, non-blurred nodes get
    // damaged while avoiding to re-render the whole nodes blur region. It
    // also allows for node-individual blur_data if needed in the future.
    for (int i = list_len - 1; i >= 0; i--) {
      struct render_list_entry* entry = &list_data[i];
      struct wlr_scene_node* node = entry->node;
      if (node->type != WLR_SCENE_NODE_OPTIMIZED_BLUR && node->type != WLR_SCENE_NODE_BLUR) {
        continue;
      }
      struct blur_data blur_data = scene_output->scene->blur_data;
      if (node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
        const struct wlr_scene_optimized_blur* optimized_node = wlr_scene_optimized_blur_from_node(node);
        if (!blur_usage.has_optimized_consumer || !optimized_node->dirty || !is_scene_blur_enabled(&blur_data)) {
          continue;
        }
        bool opt_touched = full_damage;
        if (!opt_touched) {
          opt_touched = apply_blur_region(node, &blur_data, &render_data, state, &original_damage, NULL);
          opt_touched |= rebuild_optimized_blur;
        }
        if (opt_touched) {
          fx_pass->has_blur = true;
          optimized_ready = true;
          optimized_no_blur_ready |= blur_usage.has_partial_optimized;
        }
        continue;
      }
      bool used_optimized = false;
      if (!scene_blur_is_live(
              scene_output->scene, node, &render_data, fx_pass, optimized_ready, optimized_no_blur_ready, &blur_data,
              &used_optimized
          )) {
        fx_pass->has_blur |= used_optimized;
        continue;
      }

      if (!blur_composition) {
        fx_pass->has_blur = true;
        continue;
      }

      // End early. No need to compensate for blur if the whole output
      // is damaged anyway, but still make sure to let the renderer know that
      // there's blur nodes to render.
      if (full_damage) {
        should_compensate_blur = false;
        fx_pass->has_blur = true;
        break;
      }

      if (apply_blur_region(node, &blur_data, &render_data, state, &original_damage, &blur_padding_region)) {
        should_compensate_blur = true;
        fx_pass->has_blur = true;
      }
    }

    // Expand the damage to compensate for blur
    if (should_compensate_blur) {
      // Compute the padding pixels around the blur where artifacts will be drawn
      pixman_region32_subtract(&fx_pass->blur_padding_region, &blur_padding_region, &render_data.damage);
      // Make sure that the padding and damage doesn't exceed the output bounds
      pixman_region32_intersect_rect(
          &fx_pass->blur_padding_region, &fx_pass->blur_padding_region, 0, 0, output->width, output->height
      );

      // Combine with the render damage (we need to redraw the padding area as well)
      pixman_region32_union(&render_data.damage, &render_data.damage, &fx_pass->blur_padding_region);
      pixman_region32_intersect_rect(&render_data.damage, &render_data.damage, 0, 0, output->width, output->height);
    }

    pixman_region32_fini(&blur_padding_region);
  }
  if (track_blur_damage) {
    pixman_region32_fini(&original_damage);
  }

  if (fx_pass->has_blur || render_data.transient_effects || render_data.persistent_visible) {
    TRACY_ZONE_START_N("fx_render_pass_init_offscreen_buffers");
    TRACY_ZONE_TEXT(output->name, strlen(output->name));
    const bool initialized = fx_render_pass_init_offscreen_buffers(render_pass, output);
    TRACY_ZONE_END;
    if (!initialized) {
      fx_pass->animation_failed = true;
      fx_pass->has_blur = false;
      should_compensate_blur = false;
    }
  }
  struct fx_framebuffer* blur_saved_pixels = NULL;
  if (should_compensate_blur) {
    // Capture the padding pixels around the blur where artifacts will be drawn
    // and draw them back after rendering the scene.
    blur_saved_pixels = fx_render_pass_blur_saved_pixels_buffer(fx_pass);
    if (blur_saved_pixels != NULL) {
      fx_render_pass_read_to_buffer(fx_pass, &fx_pass->blur_padding_region, blur_saved_pixels, fx_pass->buffer);
    }
  }

  pixman_region32_t background;
  pixman_region32_init(&background);
  pixman_region32_copy(&background, &render_data.damage);

  // Cull areas of the background that are occluded by opaque regions of
  // scene nodes above. Those scene nodes will just render atop having us
  // never see the background.
  if (scene_output->scene->calculate_visibility && !capture_exclusion) {
    for (int i = list_len - 1; i >= 0; i--) {
      struct render_list_entry* entry = &list_data[i];

      // We must only cull opaque regions that are visible by the node.
      // The node's visibility will have the knowledge of a black rect
      // that may have been omitted from the render list via the black
      // rect optimization. In order to ensure we don't cull background
      // rendering in that black rect region, consider the node's visibility.
      pixman_region32_t opaque;
      pixman_region32_init(&opaque);
      scene_node_opaque_region(effects, entry->node, entry->x, entry->y, &opaque);
      pixman_region32_intersect(&opaque, &opaque, &entry->node->visible);
      pixman_region32_translate(&opaque, -scene_output->x, -scene_output->y);
      logical_to_buffer_coords(&opaque, &render_data, false);
      pixman_region32_subtract(&background, &background, &opaque);
      pixman_region32_fini(&opaque);
    }

    if (floor(render_data.scale) != render_data.scale) {
      wlr_region_expand(&background, &background, 1);

      // reintersect with the damage because we never want to render
      // outside of the damage region
      pixman_region32_intersect(&background, &background, &render_data.damage);
    }
  }

  // Replace damaged pixels, including alpha, rather than blending with the
  // previous frame retained in this swapchain buffer.
  render_background(render_pass, scene_output->scene, buffer, &background, WLR_RENDER_BLEND_MODE_NONE);
  pixman_region32_fini(&background);

  // The capture composition samples eligible buffers. The display then adds
  // sampling notifications for protected buffers omitted from capture.
  bool cursors_drawn = false;
  bool capture_failed = capture_unavailable;
  if (unfiltered_pass) {
    struct render_data clean = render_data;
    clean.effect_capture = true;
    clean.include_capture_effects = capture_exclusion && (output_effects == NULL || output_effects->in_capture);
    if (capture_exclusion) {
      capture_failed = !render_capture_exclusion(&clean, options);
    } else {
      render_workspace_scene(options, &clean);
    }
    if (!capture_failed) {
      render_output_effects(output_effects, &clean);
      capture_failed = capture_exclusion && fx_pass->animation_failed;
    }
    wlr_output_add_software_cursors_to_render_pass(output, render_pass, &render_data.damage);
    if (!capture_failed && fx_render_pass_save_effect_capture(fx_pass)) {
      fx_pass->output_buffer->effect_capture_owner = scene_output;
      // Start the display composition from the background again.
      render_background(render_pass, scene_output->scene, buffer, &render_data.damage, WLR_RENDER_BLEND_MODE_NONE);
      render_data.sampled_earlier = true;
      render_workspace_scene(options, &render_data);
    } else {
      capture_failed |= capture_exclusion;
      if (capture_exclusion) {
        // A failed capture must not replace the local scene with the filtered
        // composition. Imports of this protected buffer will fail closed.
        fx_pass->animation_failed = false;
        render_background(render_pass, scene_output->scene, buffer, &render_data.damage, WLR_RENDER_BLEND_MODE_NONE);
        render_data.sampled_earlier = true;
        render_workspace_scene(options, &render_data);
      } else {
        cursors_drawn = true;
      }
    }
  } else {
    render_workspace_scene(options, &render_data);
  }
  for (int i = list_len - 1; i >= 0; i--) {
    struct render_list_entry* entry = &list_data[i];

    if (entry->node->type == WLR_SCENE_NODE_BUFFER) {
      struct wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(entry->node);

      // Direct scanout counts up to DMABUF_FEEDBACK_DEBOUNCE_FRAMES before sending new dmabuf
      // feedback, and on composition we wait until it hits zero again. If we knew that an
      // entry could never be a scanout candidate, we could send feedback to it
      // unconditionally without debounce, but for now it is all or nothing
      if (scene_output->dmabuf_feedback_debounce == 0 && buffer->primary_output == scene_output) {
        struct wlr_linux_dmabuf_feedback_v1_init_options options = {
            .main_renderer = output->renderer,
            .scanout_primary_output = NULL,
        };

        scene_buffer_send_dmabuf_feedback(scene_output->scene, buffer, &options);
      }
    }
  }

  // A frame left unfiltered for a failed capture save shows no output effects either.
  if (!cursors_drawn) {
    render_output_effects(output_effects, &render_data);
  }

  if (debug_damage == WLR_SCENE_DEBUG_DAMAGE_HIGHLIGHT) {
    struct highlight_region* damage;
    wl_list_for_each(damage, &scene_output->damage_highlight_regions, link) {
      struct timespec time_diff;
      timespec_sub(&time_diff, &now, &damage->when);
      int64_t time_diff_ms = timespec_to_msec(&time_diff);
      float alpha = 1.0 - (double)time_diff_ms / HIGHLIGHT_DAMAGE_FADEOUT_TIME;

      wlr_render_pass_add_rect(
          render_pass,
          &(struct wlr_render_rect_options){
              .box = {.width = buffer->width, .height = buffer->height},
              .color = {.r = alpha * 0.5, .g = 0, .b = 0, .a = alpha * 0.5},
              .clip = &damage->region,
          }
      );
    }
  }

  if (!cursors_drawn) {
    wlr_output_add_software_cursors_to_render_pass(output, render_pass, &render_data.damage);
  }

  if (blur_saved_pixels != NULL) {
    // Render the saved pixels over the blur artifacts
    fx_render_pass_read_to_buffer(fx_pass, &fx_pass->blur_padding_region, fx_pass->buffer, blur_saved_pixels);
  }

  pixman_region32_fini(&render_data.damage);

  struct fx_framebuffer* output_buffer = fx_pass->output_buffer;
  if (fx_pass->fx_offscreen_buffers == NULL && fbos != NULL) {
    fx_pass->fx_offscreen_buffers = fbos;
  }
  const bool submitted = wlr_render_pass_submit(render_pass);
  // Internal effect copies must read the in-progress composition. Publish the
  // capture guard after submission, before committing it to protocol consumers.
  output_buffer->capture_policy_owner = scene_output;
  output_buffer->capture_protected = capture_exclusion || umbrielfx_scene_has_capture_exclusion(scene_output->scene);
  if (capture_failed) {
    fx_framebuffer_release_effect_capture(output_buffer);
  }
  if (!submitted) {
    wlr_buffer_unlock(buffer);

    // if we failed to render the buffer, it will have undefined contents
    // Trash the damage ring
    wlr_damage_ring_add_whole(&scene_output->damage_ring);

    TRACY_MARK_FRAME;
    return false;
  }

  wlr_output_state_set_buffer(state, buffer);
  wlr_buffer_unlock(buffer);

  if (scene_output->in_timeline != NULL) {
    wlr_output_state_set_wait_timeline(state, scene_output->in_timeline, scene_output->in_point);
    scene_output->out_point++;
    wlr_output_state_set_signal_timeline(state, scene_output->out_timeline, scene_output->out_point);
  }

  if (!render_gamma_lut) {
    scene_output_state_attempt_gamma(scene_output, state);
  }

  TRACY_MARK_FRAME;
  return true;
}

bool wlr_scene_output_build_state(
    struct wlr_scene_output* scene_output, struct wlr_output_state* state,
    const struct wlr_scene_output_state_options* options
) {
  struct wlr_output* output = scene_output->output;
  const bool enabled = state->committed & WLR_OUTPUT_STATE_ENABLED ? state->enabled : output->enabled;
  // Lock before collecting cursors for a pending HDR frame, then restore the
  // live output's policy until commit. Unlocking does not immediately restore
  // a hardware plane, so the pending frame keeps its composited cursor.
  scene_output_update_hdr_white_point_cursor(scene_output, output_pending_image_description(output, state), enabled);
  const bool success = scene_output_build_state(scene_output, state, options);
  scene_output_update_hdr_white_point_cursor(scene_output, output->image_description, output->enabled);
  return success;
}

int64_t wlr_scene_timer_get_duration_ns(struct wlr_scene_timer* timer) {
  int64_t pre_render = timer->pre_render_duration;
  if (!timer->render_timer) {
    return pre_render;
  }
  int64_t render = wlr_render_timer_get_duration_ns(timer->render_timer);
  return render != -1 ? pre_render + render : -1;
}

void wlr_scene_timer_finish(struct wlr_scene_timer* timer) {
  if (timer->render_timer) {
    wlr_render_timer_destroy(timer->render_timer);
  }
}

static void
scene_node_send_frame_done(struct wlr_scene_node* node, struct wlr_scene_output* scene_output, struct timespec* now) {
  if (!node->enabled) {
    return;
  }

  if (node->type == WLR_SCENE_NODE_BUFFER) {
    struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(node);
    struct wlr_scene_frame_done_event event = {
        .output = scene_output,
        .when = *now,
    };
    wlr_scene_buffer_send_frame_done(scene_buffer, &event);
  } else if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_tree* scene_tree = wlr_scene_tree_from_node(node);
    struct wlr_scene_node* child;
    wl_list_for_each(child, &scene_tree->children, link) { scene_node_send_frame_done(child, scene_output, now); }
  }
}

void wlr_scene_output_send_frame_done(struct wlr_scene_output* scene_output, struct timespec* now) {
  scene_node_send_frame_done(&scene_output->scene->tree.node, scene_output, now);
}

static void scene_output_for_each_scene_buffer(
    const struct wlr_box* output_box, struct wlr_scene_node* node, int lx, int ly,
    wlr_scene_buffer_iterator_func_t user_iterator, void* user_data
) {
  if (!node->enabled) {
    return;
  }

  lx += node->x;
  ly += node->y;

  if (node->type == WLR_SCENE_NODE_BUFFER) {
    struct wlr_box node_box = {.x = lx, .y = ly};
    scene_node_get_size(node, &node_box.width, &node_box.height);
    scene_presentation_bounds(node, &node_box);

    struct wlr_box intersection;
    if (wlr_box_intersection(&intersection, output_box, &node_box)) {
      struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(node);
      user_iterator(scene_buffer, lx, ly, user_data);
    }
  } else if (node->type == WLR_SCENE_NODE_TREE) {
    struct wlr_scene_tree* scene_tree = wlr_scene_tree_from_node(node);
    struct wlr_scene_node* child;
    wl_list_for_each(child, &scene_tree->children, link) {
      scene_output_for_each_scene_buffer(output_box, child, lx, ly, user_iterator, user_data);
    }
  }
}

void wlr_scene_output_for_each_buffer(
    struct wlr_scene_output* scene_output, wlr_scene_buffer_iterator_func_t iterator, void* user_data
) {
  struct wlr_box box = {.x = scene_output->x, .y = scene_output->y};
  wlr_output_effective_resolution(scene_output->output, &box.width, &box.height);
  scene_output_for_each_scene_buffer(&box, &scene_output->scene->tree.node, 0, 0, iterator, user_data);
}
