#include "types/scene/dim.h"

#include "types/scene/presentation.h"
#include "types/wlr_scene.h"
#include "umbrielfx/types/scene/background.h"
#include "umbrielfx/types/scene_capture.h"
#include "umbrielfx/types/wlr_scene.h"

#include <assert.h>
#include <pixman.h>
#include <stdlib.h>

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

bool scene_node_is_dim_rect(struct wlr_scene_node* node) {
  return wlr_addon_find(&node->addons, &scene_dim_rect_impl, &scene_dim_rect_impl) != NULL;
}
