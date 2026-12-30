#include "types/scene/capture_policy.h"

#include "render/fx_renderer/fx_renderer.h"
#include "types/scene/effects.h"
#include "types/scene/output_effects.h"
#include "types/wlr_scene.h"
#include "umbrielfx/types/scene_capture.h"
#include "umbrielfx/types/wlr_scene.h"

#include <assert.h>
#include <stdlib.h>

struct capture_policy {
  bool excluded;
  struct wl_list nodes;
};

bool umbrielfx_scene_has_capture_exclusion(struct wlr_scene* scene) {
  return scene->capture_policy_failed || scene->capture_protected_nodes > 0;
}

void capture_policy_forget_output(struct wlr_scene_output* scene_output) {
  if (scene_output->output->renderer == NULL || !wlr_renderer_is_fx(scene_output->output->renderer)) {
    return;
  }
  struct fx_framebuffer* buffer;
  wl_list_for_each(buffer, &fx_get_renderer(scene_output->output->renderer)->buffers, link) {
    if (buffer->capture_policy_owner == scene_output) {
      buffer->capture_policy_owner = NULL;
    }
  }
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

void capture_policy_reparent(struct wlr_scene_node* node, struct wlr_scene* from, struct wlr_scene* to) {
  if (from == to) {
    return;
  }
  if (from->capture_protected_nodes > 0) {
    capture_policy_move_counts(node, from, to);
  }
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
