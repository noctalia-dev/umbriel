#include "types/scene/input.h"

#include "types/scene/clip.h"
#include "types/scene/dim.h"
#include "types/scene/presentation.h"
#include "types/scene/update.h"
#include "types/wlr_scene.h"
#include "umbrielfx/types/scene/input.h"

#include <math.h>
#include <stdlib.h>
#include <wlr/util/addon.h>

static void destroy_input_transparency(struct wlr_addon* addon) {
  wlr_addon_finish(addon);
  free(addon);
}

static const struct wlr_addon_interface input_transparency_impl = {
    .name = "wlr_scene.input_transparency",
    .destroy = destroy_input_transparency,
};

bool wlr_scene_node_set_input_transparent(struct wlr_scene_node* node, bool transparent) {
  struct wlr_addon* addon = wlr_addon_find(&node->addons, NULL, &input_transparency_impl);
  if (transparent && addon == NULL) {
    addon = calloc(1, sizeof(*addon));
    if (addon == NULL) {
      return false;
    }
    wlr_addon_init(addon, &node->addons, NULL, &input_transparency_impl);
    scene_node_note_input(node);
  } else if (!transparent && addon != NULL) {
    destroy_input_transparency(addon);
    scene_node_note_input(node);
  }
  return true;
}

bool scene_node_input_hidden(struct wlr_scene_node* node, const struct wlr_scene_node* excluded) {
  if (scene_node_is_dim_rect(node)) {
    return true;
  }
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    if (node == excluded || wlr_addon_find(&node->addons, NULL, &input_transparency_impl) != NULL) {
      return true;
    }
  }
  return false;
}

bool scene_node_map_point(
    struct wlr_scene_node* node, int lx, int ly, const pixman_region32_t* clip, double* x, double* y
) {
  if (clip != NULL && !pixman_region32_contains_point(clip, floor(*x), floor(*y), NULL)) {
    // Clipped away: the point falls through to whatever is below.
    return false;
  }

  const struct scene_presentation map = scene_presentation_transform(node);
  double rx = (*x - map.x) / map.scale_x - lx;
  double ry = (*y - map.y) / map.scale_y - ly;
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
                               &clip, floor((*x - ancestor_map.x) / ancestor_map.scale_x),
                               floor((*y - ancestor_map.y) / ancestor_map.scale_y), NULL
          );
      pixman_region32_fini(&clip);
      if (outside) {
        return false;
      }
      cx -= ancestor->x;
      cy -= ancestor->y;
    }
  }
  *x = rx;
  *y = ry;
  return true;
}

bool scene_node_shape_accepts_point(struct wlr_scene_node* node, double x, double y) {
  if (node->type != WLR_SCENE_NODE_RECT) {
    // Borders, shadows and blurs only decorate.
    return false;
  }
  const struct wlr_scene_rect* rect = wlr_scene_rect_from_node(node);
  // The retained side of the clip also owns input.
  return rect->accepts_input
      && (wlr_box_empty(&rect->clipped_region.area)
          || wlr_box_contains_point(&rect->clipped_region.area, x, y) == rect->clipped_region.inside);
}
