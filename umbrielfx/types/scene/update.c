#include "types/scene/update.h"

#include "types/scene/effects.h"
#include "types/wlr_scene.h"
#include "umbrielfx/types/scene/input.h"
#include "umbrielfx/types/scene/update.h"
#include "umbrielfx/types/wlr_scene.h"

#include <assert.h>
#include <pixman.h>
#include <stdlib.h>

// Observe subtree changes without extending the node/tree structs shared with
// wlroots. Only roots with listeners allocate this addon.
struct scene_node_update_observer {
  struct wlr_addon addon;
  struct wl_signal update;
  struct wl_signal input;
};

static void scene_node_update_observer_destroy(struct wlr_addon* addon) {
  struct scene_node_update_observer* observer = wl_container_of(addon, observer, addon);
  assert(wl_list_empty(&observer->update.listener_list));
  assert(wl_list_empty(&observer->input.listener_list));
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

static struct scene_node_update_observer* scene_node_update_observer_ensure(struct wlr_scene_node* node) {
  struct scene_node_update_observer* observer = scene_node_update_observer_get(node);
  if (observer == NULL) {
    observer = calloc(1, sizeof(*observer));
    if (observer == NULL) {
      return NULL;
    }
    wl_signal_init(&observer->update);
    wl_signal_init(&observer->input);
    wlr_addon_init(&observer->addon, &node->addons, &scene_node_update_observer_impl, &scene_node_update_observer_impl);
  }
  return observer;
}

bool wlr_scene_node_add_update_listener(struct wlr_scene_node* node, struct wl_listener* listener) {
  struct scene_node_update_observer* observer = scene_node_update_observer_ensure(node);
  if (observer == NULL) {
    return false;
  }
  wl_signal_add(&observer->update, listener);
  return true;
}

bool wlr_scene_node_add_input_listener(struct wlr_scene_node* node, struct wl_listener* listener) {
  struct scene_node_update_observer* observer = scene_node_update_observer_ensure(node);
  if (observer == NULL) {
    return false;
  }
  wl_signal_add(&observer->input, listener);
  return true;
}

void scene_node_note_input(struct wlr_scene_node* node) {
  struct wlr_scene_node* changed = node;
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    struct scene_node_update_observer* observer = scene_node_update_observer_get(node);
    if (observer != NULL) {
      wl_signal_emit_mutable(&observer->input, changed);
    }
  }
}

void scene_node_note_update(struct wlr_scene_node* node) {
  struct wlr_scene_output* output;
  wl_list_for_each(output, &scene_node_get_root(node)->outputs, link) {
    if (output->capture_exclusion_active) {
      scene_output_damage_whole(output);
    }
  }
  struct wlr_scene_node* changed = node;
  scene_effects_note_update(changed);
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    struct scene_node_update_observer* observer = scene_node_update_observer_get(node);
    if (observer != NULL) {
      wl_signal_emit_mutable(&observer->update, changed);
    }
  }
}
// Records an update for the open batch: `update` is where visibility must be
// recomputed, `damage` what must be repainted whatever the nodes show now.
void scene_batch_update(struct wlr_scene* scene, const pixman_region32_t* update, const pixman_region32_t* damage) {
  pixman_region32_union(&scene->batch_update_region, &scene->batch_update_region, update);
  if (damage != NULL) {
    pixman_region32_union(&scene->batch_damage, &scene->batch_damage, damage);
  }
}

void umbrielfx_scene_begin_update_batch(struct wlr_scene* scene) {
  if (scene->update_batch_depth++ == 0) {
    pixman_region32_init(&scene->batch_update_region);
    pixman_region32_init(&scene->batch_damage);
  }
}

void umbrielfx_scene_end_update_batch(struct wlr_scene* scene) {
  assert(scene->update_batch_depth > 0);
  if (--scene->update_batch_depth > 0) {
    return;
  }
  // Flush from copies: output enter and leave listeners run inside the walk
  // and may update nodes, which apply at once or open a new batch.
  pixman_region32_t update, damage;
  pixman_region32_init(&update);
  pixman_region32_init(&damage);
  pixman_region32_copy(&update, &scene->batch_update_region);
  pixman_region32_copy(&damage, &scene->batch_damage);
  pixman_region32_fini(&scene->batch_update_region);
  pixman_region32_fini(&scene->batch_damage);

  if (pixman_region32_not_empty(&update)) {
    // The setters recorded each changed node's old visibility, so only newly
    // visible pixels still need damage. They lie inside update, which damage
    // may already cover. perf-budget-update-batch pins this.
    scene_update_region_collect(scene, &update, pixman_region32_equal(&update, &damage) ? NULL : &damage);
  }
  scene_damage_outputs(scene, &damage);

  pixman_region32_fini(&damage);
  pixman_region32_fini(&update);
}
