#include "types/scene/visibility.h"

#include "render/fx_renderer/corner_shape.h"
#include "render/fx_renderer/effect.h"
#include "types/scene/blur_damage.h"
#include "types/scene/clip.h"
#include "types/scene/presentation.h"
#include "types/wlr_scene.h"
#include "umbrielfx/types/fx/blur_data.h"
#include "umbrielfx/types/scene/blur.h"

#include <math.h>
#include <wlr/types/wlr_output.h>
#include <wlr/util/region.h>

// The opaque region always excludes the smooth corner's larger box: in circular mode it only costs a little occlusion
// culling. Pinned by umbrielfx/tests/effects.c (corner-shape).
static pixman_region32_t
create_corner_location_region(struct fx_corner_radii radii, int x, int y, int width, int height) {
  const struct fx_corner_radii corners = {
      .top_left = fx_smooth_corner_extent(radii.top_left, width, height),
      .top_right = fx_smooth_corner_extent(radii.top_right, width, height),
      .bottom_right = fx_smooth_corner_extent(radii.bottom_right, width, height),
      .bottom_left = fx_smooth_corner_extent(radii.bottom_left, width, height),
  };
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

static void subtract_box_corners(
    const struct scene_presentation* map, const struct wlr_box* box, struct fx_corner_radii radii,
    pixman_region32_t* opaque
) {
  if (fx_corner_radii_is_empty(&radii)) {
    return;
  }
  // Boxes scale with presentation, but rendered radii retain their logical size.
  const struct wlr_fbox presented = presentation_box(box, map);
  const struct wlr_box arc_box = presentation_bounds(&presented, false);
  pixman_region32_t corners = create_corner_location_region(radii, arc_box.x, arc_box.y, arc_box.width, arc_box.height);
  pixman_region32_subtract(opaque, opaque, &corners);
  pixman_region32_fini(&corners);
}

// Removes the area under the node's rounded corners from its presented opaque region.
static void subtract_node_corners(
    const struct scene_presentation* map, struct wlr_scene_node* node, int x, int y, pixman_region32_t* opaque
) {
  struct wlr_box box = {x, y, 0, 0};
  scene_node_get_size(node, &box.width, &box.height);
  if (node->type == WLR_SCENE_NODE_RECT) {
    const struct wlr_scene_rect* rect = wlr_scene_rect_from_node(node);
    subtract_box_corners(map, &box, rect->corners, opaque);
    if (rect->clipped_region.inside) {
      const struct wlr_box* clipped = &rect->clipped_region.area;
      box = (struct wlr_box){x + clipped->x, y + clipped->y, clipped->width, clipped->height};
      subtract_box_corners(map, &box, rect->clipped_region.corners, opaque);
    }
  } else if (node->type == WLR_SCENE_NODE_BUFFER) {
    const struct wlr_scene_buffer* buffer = wlr_scene_buffer_from_node(node);
    const struct wlr_box* corner_box = &buffer->corner_box;
    if (!wlr_box_empty(corner_box)) {
      box = (struct wlr_box){x + corner_box->x, y + corner_box->y, corner_box->width, corner_box->height};
    }
    subtract_box_corners(map, &box, buffer->corners, opaque);
  }
}

void scene_node_opaque_region(
    const struct scene_effects* effects, struct wlr_scene_node* node, int x, int y, pixman_region32_t* opaque
) {
  const struct scene_presentation map = scene_presentation_transform(node);
  scene_node_logical_opaque_region(effects, node, x, y, opaque);
  if (!map.active) {
    subtract_node_corners(&map, node, x, y, opaque);
    return;
  }
  int lx, ly;
  wlr_scene_node_coords(node, &lx, &ly);
  pixman_region32_translate(opaque, lx - x, ly - y);
  scene_presentation_region(node, opaque, false);
  subtract_node_corners(&map, node, lx, ly, opaque);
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

bool scene_effect_keeps_input(const struct scene_animation* animation) {
  if (animation->full_damage_box) {
    return true;
  }
  for (unsigned slot = 0; slot < FX_ANIMATION_SLOTS; slot++) {
    if (animation->shaders[slot] != NULL && animation->parameters[slot].freeze_history) {
      return true;
    }
  }
  return false;
}

static void reveal_around(
    const struct wlr_scene_node* node, int distance, const pixman_region32_t* update_region, pixman_region32_t* visible
) {
  pixman_region32_t samples;
  pixman_region32_init(&samples);
  wlr_region_expand(&samples, &node->visible, distance);
  pixman_region32_intersect(&samples, &samples, update_region);
  pixman_region32_union(visible, visible, &samples);
  pixman_region32_fini(&samples);
}

void scene_node_reveal_samples(
    struct wlr_scene* scene, struct wlr_scene_node* node, const struct scene_animation* animation,
    const pixman_region32_t* update_region, pixman_region32_t* visible
) {
  if (pixman_region32_empty(&node->visible) || pixman_region32_equal(visible, update_region)) {
    return;
  }
  struct blur_data effective;
  if (node->type == WLR_SCENE_NODE_BLUR
      && !wlr_scene_blur_from_node(node)->should_only_blur_bottom_layer
      && scene_blur_node_effective(scene, wlr_scene_blur_from_node(node), &effective)) {
    float scale = 1.0f;
    struct wlr_scene_output* output;
    wl_list_for_each(output, &scene->outputs, link) { scale = fminf(scale, output->output->scale); }
    reveal_around(node, (int)ceilf(blur_data_calc_size(&effective) / scale), update_region, visible);
  }
  if (animation != NULL && animation->node == node) {
    const struct fx_effect_shader* shader = animation->shaders[FX_SLOT_WINDOW];
    if (shader != NULL && shader->kind == FX_EFFECT_BACKDROP) {
      reveal_around(node, fx_effect_shader_backdrop_support(shader, 1.0F), update_region, visible);
    }
  }
}
