#include "umbrielfx/types/wlr_scene.h"

#include "render/color.h"
#include "render/fx_renderer/animation_history.h"
#include "render/fx_renderer/corner_shape.h"
#include "render/fx_renderer/effect.h"
#include "render/fx_renderer/fx_renderer.h"
#include "render/tracy.h"
#include "types/fx/clipped_region.h"
#include "types/scene/blur_damage.h"
#include "types/scene/capture_policy.h"
#include "types/scene/clip.h"
#include "types/scene/dim.h"
#include "types/scene/effects.h"
#include "types/scene/output_color.h"
#include "types/scene/output_effects.h"
#include "types/scene/presentation.h"
#include "types/scene/render.h"
#include "types/scene/render_animation.h"
#include "types/scene/render_capture.h"
#include "types/scene/render_fx_nodes.h"
#include "types/scene/update.h"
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

void scene_node_init(struct wlr_scene_node* node, enum wlr_scene_node_type type, struct wlr_scene_tree* parent) {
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

struct highlight_region {
  pixman_region32_t region;
  struct timespec when;
  struct wl_list link;
};

static void scene_buffer_set_buffer(struct wlr_scene_buffer* scene_buffer, struct wlr_buffer* buffer);
static void scene_buffer_set_texture(struct wlr_scene_buffer* scene_buffer, struct wlr_texture* texture);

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
  wl_list_init(&scene->cast_shadows);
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
  case WLR_SCENE_NODE_BLUR:
    struct wlr_box node_box = {.x = lx, .y = ly};
    scene_node_get_size(node, &node_box.width, &node_box.height);
    scene_presentation_bounds(node, &node_box);
    found = wlr_box_intersection(&node_box, &node_box, box) && iterator(node, lx, ly, acc_clip, user_data);
    break;
  }

  pixman_region32_fini(&local_clip);
  return found;
}

bool scene_nodes_in_box(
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

    // subtract clipped area from opaque region
    if (!wlr_box_empty(&scene_rect->clipped_region.area)) {
      struct wlr_box* clipped = &scene_rect->clipped_region.area;
      pixman_region32_t clipped_region;
      pixman_region32_init_rect(&clipped_region, clipped->x + x, clipped->y + y, clipped->width, clipped->height);
      if (scene_rect->clipped_region.inside) {
        pixman_region32_intersect(opaque, opaque, &clipped_region);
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

    // The draw is confined to the corner box, so the part outside it is not opaque.
    const struct wlr_box* corner_box = &scene_buffer->corner_box;
    if (!wlr_box_empty(corner_box)) {
      pixman_region32_intersect_rect(
          opaque, opaque, corner_box->x + x, corner_box->y + y, corner_box->width, corner_box->height
      );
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

static void scene_node_opaque_region(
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
  // A batch already damaged changed nodes' old pixels. Collect visibility gains only.
  pixman_region32_t* visible_out;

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

void scale_region(pixman_region32_t* region, float scale, bool round_up) {
  wlr_region_scale(region, region, scale);

  if (round_up && floor(scale) != scale) {
    wlr_region_expand(region, region, 1);
  }
}

void logical_to_buffer_coords(pixman_region32_t* region, const struct render_data* data, bool round_up) {
  enum wl_output_transform transform = wlr_output_transform_invert(data->transform);
  scale_region(region, data->scale, round_up);
  wlr_region_transform(region, region, transform, data->trans_width, data->trans_height);
  pixman_region32_translate(region, data->capture_x, data->capture_y);
}

void output_to_buffer_coords(pixman_region32_t* damage, struct wlr_output* output) {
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

static void scale_output_box(struct wlr_box* box, const struct render_data* data) {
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
}

void transform_output_box(struct wlr_box* box, const struct render_data* data) {
  scale_output_box(box, data);
  enum wl_output_transform transform = wlr_output_transform_invert(data->transform);
  wlr_box_transform(box, box, transform, data->trans_width, data->trans_height);
  box->x += data->capture_x;
  box->y += data->capture_y;
}

static int scale_region_edge(int edge, int length, int pixel_origin, int pixel_length, float scale) {
  // The texture fills its destination box, including any extra texel at the far edge.
  return pixel_origin + (edge == length ? pixel_length : (int)round(edge * scale));
}

// Like logical_to_buffer_coords, but a physical pixel belongs to the result only when its center lies inside the
// region: each edge rounds to the nearest pixel instead of outward.
void logical_to_buffer_pixel_centers(
    pixman_region32_t* region, const struct render_data* data, const struct wlr_box* surface
) {
  struct wlr_box logical = {0}, pixels = {0};
  if (surface != NULL) {
    logical = pixels = *surface;
    scale_output_box(&pixels, data);
  }
  int count = 0;
  const pixman_box32_t* rects = pixman_region32_rectangles(region, &count);
  // One validation pass: a union per rectangle is quadratic, and an X11 shape can hold thousands of rows.
  pixman_box32_t* boxes = malloc(count * sizeof(*boxes));
  if (boxes == NULL) {
    count = 0;
  }
  for (int i = 0; i < count; i++) {
    boxes[i] = (pixman_box32_t){
        .x1 = scale_region_edge(rects[i].x1 - logical.x, logical.width, pixels.x, pixels.width, data->scale),
        .y1 = scale_region_edge(rects[i].y1 - logical.y, logical.height, pixels.y, pixels.height, data->scale),
        .x2 = scale_region_edge(rects[i].x2 - logical.x, logical.width, pixels.x, pixels.width, data->scale),
        .y2 = scale_region_edge(rects[i].y2 - logical.y, logical.height, pixels.y, pixels.height, data->scale),
    };
  }
  pixman_region32_fini(region);
  pixman_region32_init_rects(region, boxes, count);
  free(boxes);
  enum wl_output_transform transform = wlr_output_transform_invert(data->transform);
  wlr_region_transform(region, region, transform, data->trans_width, data->trans_height);
  pixman_region32_translate(region, data->capture_x, data->capture_y);
}

void scene_output_damage(struct wlr_scene_output* scene_output, const pixman_region32_t* damage) {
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

void scene_output_damage_whole(struct wlr_scene_output* scene_output) {
  struct wlr_output* output = scene_output->output;

  pixman_region32_t damage;
  pixman_region32_init_rect(&damage, 0, 0, output->width, output->height);
  scene_output_damage(scene_output, &damage);
  pixman_region32_fini(&damage);
}

void scene_damage_outputs(struct wlr_scene* scene, const pixman_region32_t* damage) {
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
  pixman_region32_t previous;
  if (data->visible_out != NULL) {
    // Transfer ownership rather than copying a potentially fragmented region.
    previous = node->visible;
    pixman_region32_init(&node->visible);
    pixman_region32_subtract(&node->visible, &previous, data->update_region);
  } else {
    pixman_region32_subtract(&node->visible, &node->visible, data->update_region);
  }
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
  if (data->visible_out != NULL) {
    // An unchanged occluder is visible over the update but needs no repaint.
    pixman_region32_subtract(&previous, &node->visible, &previous);
    pixman_region32_union(data->visible_out, data->visible_out, &previous);
    pixman_region32_fini(&previous);
  }

  if (node->type == WLR_SCENE_NODE_BLUR && pixman_region32_not_empty(&node->visible)) {
    const struct wlr_scene_blur* blur = wlr_scene_blur_from_node(node);
    struct blur_data effective;
    if (blur->should_only_blur_bottom_layer) {
      data->seen_optimized_blur_consumer |= scene_blur_node_effective(data->scene, blur, NULL);
    } else if (
        data->calculate_visibility
        && !pixman_region32_equal(data->visible, data->update_region)
        && scene_blur_node_effective(data->scene, blur, &effective)
    ) {
      // Live blur samples behind opaque edges. Restore only that footprint for nodes below the blur.
      float scale = 1.0f;
      struct wlr_scene_output* output;
      wl_list_for_each(output, data->outputs, link) { scale = fminf(scale, output->output->scale); }
      pixman_region32_t samples;
      pixman_region32_init(&samples);
      wlr_region_expand(&samples, &node->visible, (int)ceilf(blur_data_calc_size(&effective) / scale));
      pixman_region32_intersect(&samples, &samples, data->update_region);
      pixman_region32_union(data->visible, data->visible, &samples);
      pixman_region32_fini(&samples);
    }
  }

  if (animation != NULL && animation->node == node && scene_backdrop_animation(data->effects, node) != NULL) {
    pixman_region32_t support;
    pixman_region32_init(&support);
    wlr_region_expand(
        &support, &node->visible, fx_effect_shader_backdrop_support(animation->shaders[FX_SLOT_WINDOW], 1.0F)
    );
    pixman_region32_union(data->visible, data->visible, &support);
    pixman_region32_fini(&support);
    pixman_region32_intersect(data->visible, data->visible, data->update_region);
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

void scene_node_bounds(struct wlr_scene_node* node, int x, int y, pixman_region32_t* visible) {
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

void scene_update_region_collect(
    struct wlr_scene* scene, const pixman_region32_t* update_region, pixman_region32_t* visible_out
) {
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
      .visible_out = visible_out,
  };

  // update node visibility and output enter/leave events
  scene_nodes_in_box(&scene->tree.node, &data.update_box, scene_node_update_iterator, &data);

  pixman_region32_fini(&visible);
}

static void scene_update_region(struct wlr_scene* scene, const pixman_region32_t* update_region) {
  scene_update_region_collect(scene, update_region, NULL);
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
void scene_node_update(struct wlr_scene_node* node, pixman_region32_t* damage) {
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

      if (scene->update_batch_depth > 0) {
        scene_batch_update(scene, damage, damage);
      } else {
        scene_update_region(scene, damage);
        scene_damage_outputs(scene, damage);
      }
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
  const int expand = effects != NULL ? scene_node_drawn_expand(node) : 0;
  if (expand > 0) {
    wlr_region_expand(&update_region, &update_region, expand);
    if (scene->update_batch_depth == 0) {
      wlr_region_expand(damage, damage, expand);
    }
  }

  if (scene->update_batch_depth > 0) {
    // The flush adds newly visible pixels. An effect can also draw beyond
    // visibility, so keep its expanded bounds even when the node is offscreen
    // (effects-move-margin-damage).
    scene_batch_update(scene, &update_region, expand > 0 ? &update_region : damage);
    pixman_region32_fini(&update_region);
    pixman_region32_fini(damage);
    return;
  }
  scene_update_region(scene, &update_region);
  pixman_region32_fini(&update_region);

  scene_node_visibility(node, damage);
  scene_damage_outputs(scene, damage);
  pixman_region32_fini(damage);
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
  if (presentation.active || !wlr_fbox_empty(&scene_buffer->sampling_source_crop)) {
    // The integer damage mapping below doesn't account for fractional presentation or sampling crops.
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
  struct wlr_scene* scene = scene_node_get_root(&scene_buffer->node);
  if (scene->update_batch_depth > 0) {
    scene_batch_update(scene, &update_region, NULL);
  } else {
    scene_update_region(scene, &update_region);
  }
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

void wlr_scene_buffer_set_sampling_source_crop(struct wlr_scene_buffer* scene_buffer, const struct wlr_fbox* crop) {
  struct wlr_fbox box = {0};
  if (crop != NULL
      && !wlr_fbox_empty(crop)
      && !(crop->x == 0 && crop->y == 0 && crop->width == 1 && crop->height == 1)) {
    box = *crop;
  }
  if (!wlr_fbox_equal(&scene_buffer->sampling_source_crop, &box)) {
    scene_buffer->sampling_source_crop = box;
    scene_node_update(&scene_buffer->node, NULL);
  }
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

struct wlr_texture* scene_buffer_get_texture(struct wlr_scene_buffer* scene_buffer, struct wlr_renderer* renderer) {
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
  case WLR_SCENE_NODE_BORDER:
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
  case WLR_SCENE_NODE_SHADOW:
    struct wlr_scene_shadow* scene_shadow = wlr_scene_shadow_from_node(node);
    *width = scene_shadow->width;
    *height = scene_shadow->height;
    break;
  case WLR_SCENE_NODE_OPTIMIZED_BLUR:
    struct wlr_scene_optimized_blur* scene_blur = wlr_scene_optimized_blur_from_node(node);
    *width = scene_blur->width;
    *height = scene_blur->height;
    break;
  case WLR_SCENE_NODE_BLUR:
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

struct node_at_data {
  const struct wlr_scene_node* excluded;
  double lx, ly;
  double rx, ry;
  struct wlr_scene_node* node;
};

static bool
scene_node_at_iterator(struct wlr_scene_node* node, int lx, int ly, const pixman_region32_t* acc_clip, void* data) {
  struct node_at_data* at_data = data;
  if (scene_node_is_dim_rect(node)) {
    return false;
  }

  for (struct wlr_scene_node* ancestor = node; ancestor != NULL;
       ancestor = ancestor->parent ? &ancestor->parent->node : NULL) {
    if (ancestor == at_data->excluded || wlr_addon_find(&ancestor->addons, NULL, &input_transparency_impl) != NULL) {
      return false;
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

static float
get_luminance_multiplier(const struct wlr_color_luminances* src_lum, const struct wlr_color_luminances* dst_lum) {
  return (dst_lum->reference / src_lum->reference) * (src_lum->max / dst_lum->max);
}

bool scene_blur_node_effective(
    struct wlr_scene* scene, const struct wlr_scene_blur* blur, struct blur_data* effective
) {
  if (blur->alpha <= 0.0f
      || blur->strength <= 0.0f
      || (blur->has_shell_material && (!blur->shell.blur || blur->shell.tint[3] >= 1.0f))) {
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
static void snap_buffer_source_box(
    const struct wlr_scene_buffer* scene_buffer, const struct wlr_texture* texture, struct wlr_box dst_box,
    enum wl_output_transform transform, struct wlr_fbox* src_out, struct wlr_fbox* sample_out
) {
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
  *src_out = snapped_src_box;
  *sample_out = sample_box;
}

void scene_entry_render(struct render_list_entry* entry, const struct render_data* data) {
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
  if (data->covered != NULL
      && entry > data->covered_marker
      && fx_pass->animation_depth == 0
      && data->backdrop_group == NULL
      && data->workspace_group == NULL) {
    pixman_region32_subtract(&render_region, &render_region, data->covered);
  }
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
  case WLR_SCENE_NODE_BORDER:
    render_border_entry(node, data, fx_pass, &render_region, dst_box, x, y, node_transform);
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
    // Unspecified SDR resolves to sRGB only for this luminance lookup. The
    // renderer still receives zero so it can pick the pass's SDR curve.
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
    // Absolute content (Windows-scRGB) keeps 1.0 at 80 cd/m² whatever
    // sdr_white is, so undo the output's reference white.
    if (scene_buffer->absolute_luminance && data->hdr && data->output->sdr_white_level > 0.0f) {
      struct wlr_color_luminances pq_lum;
      wlr_color_transfer_function_get_default_luminance(WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ, &pq_lum);
      luminance_multiplier *= pq_lum.reference / data->output->sdr_white_level;
    }

    struct wlr_fbox src_box, sample_box;
    snap_buffer_source_box(scene_buffer, texture, dst_box, transform, &src_box, &sample_box);
    const struct wlr_fbox crop = scene_buffer->sampling_source_crop;
    if (!wlr_fbox_empty(&crop)) {
      // Keep the base texture's texel alignment and sampling bounds, not those of the moving crop.
      src_box.x += crop.x * src_box.width;
      src_box.y += crop.y * src_box.height;
      src_box.width *= crop.width;
      src_box.height *= crop.height;
    }

    struct fx_render_texture_options tex_options = {
        .base =
            (struct wlr_render_texture_options){
                .texture = texture,
                .src_box = src_box,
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
  case WLR_SCENE_NODE_SHADOW:
    render_shadow_entry(node, data, fx_pass, &render_region, dst_box, x, y, node_transform);
    break;
  case WLR_SCENE_NODE_OPTIMIZED_BLUR:
    render_optimized_blur_entry(node, data, fx_pass, scene, dst_box);
    break;
  case WLR_SCENE_NODE_BLUR:
    render_blur_entry(node, data, fx_pass, scene, &render_region, dst_box, x, y, node_transform);
    break;
  }

  pixman_region32_fini(&opaque);
  pixman_region32_fini(&render_region);
}

bool node_belongs_to(struct wlr_scene_node* node, struct wlr_scene_node* ancestor) {
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    if (node == ancestor) {
      return true;
    }
  }
  return false;
}

bool region_touches_box(const pixman_region32_t* region, const struct wlr_box* box) {
  const pixman_box32_t rect = {.x1 = box->x, .y1 = box->y, .x2 = box->x + box->width, .y2 = box->y + box->height};
  return pixman_region32_contains_rectangle(region, &rect) != PIXMAN_REGION_OUT;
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

void wlr_scene_output_damage_whole_for_test(struct wlr_scene_output* scene_output) {
  scene_output_damage_whole(scene_output);
}

void wlr_scene_output_acknowledge_damage_for_test(
    struct wlr_scene_output* scene_output, const struct wlr_output_state* state
) {
  scene_output_acknowledge_damage(scene_output, state);
}

static void scene_output_set_repeat_buffer(struct wlr_scene_output* scene_output, struct wlr_buffer* buffer) {
  if (buffer == scene_output->repeat_buffer) {
    return;
  }
  if (buffer != NULL) {
    wlr_buffer_lock(buffer);
  }
  if (scene_output->repeat_buffer != NULL) {
    wlr_buffer_unlock(scene_output->repeat_buffer);
  }
  scene_output->repeat_buffer = buffer;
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
    // Only a frame this scene composed may be presented again; a scanned-out
    // client buffer may already belong to its client.
    const bool composed = state->buffer == scene_output->composed_buffer;
    scene_output_set_repeat_buffer(scene_output, composed ? state->buffer : NULL);
  } else if (!scene_output->output->enabled) {
    scene_output_set_repeat_buffer(scene_output, NULL);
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
  scene_output_set_repeat_buffer(scene_output, NULL);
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

bool scene_node_invisible(struct wlr_scene_node* node) {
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
    if (blur->alpha <= 0.0f) {
      return true;
    }
    // A backdrop program draws at zero native strength, so only then does the addon lookup run.
    if (blur->strength <= 0.0f && !blur->has_shell_material) {
      const struct scene_animation* animation = scene_animation_get(node);
      return animation == NULL
          || animation->shaders[FX_SLOT_WINDOW] == NULL
          || animation->shaders[FX_SLOT_WINDOW]->kind != FX_EFFECT_BACKDROP;
    }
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

bool node_in_drag_animation(struct wlr_scene_node* node) {
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    const struct scene_animation* animation = scene_animation_get(node);
    if (animation != NULL && animation->shaders[FX_SLOT_DRAG] != NULL) {
      return true;
    }
  }
  return false;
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

// A topmost opaque buffer covering the whole output hides every entry below it.
// Keep direct scan-out eligible when stale blur/backdrop entries remain in the
// render list, as long as they cannot contribute a pixel.
static bool scene_entry_is_opaque_full_output(const struct render_data* data, const struct render_list_entry* entry) {
  struct wlr_scene_node* node = entry->node;
  if (node->type != WLR_SCENE_NODE_BUFFER) {
    return false;
  }
  const struct wlr_box output_box = data->logical;
  const pixman_box32_t output_region = {
      .x1 = output_box.x,
      .y1 = output_box.y,
      .x2 = output_box.x + output_box.width,
      .y2 = output_box.y + output_box.height,
  };
  if (pixman_region32_contains_rectangle(&node->visible, &output_region) != PIXMAN_REGION_IN) {
    return false;
  }
  pixman_region32_t opaque;
  pixman_region32_init(&opaque);
  scene_node_opaque_region(data->effects, node, entry->x, entry->y, &opaque);
  const bool opaque_output = pixman_region32_contains_rectangle(&opaque, &output_region) == PIXMAN_REGION_IN;
  pixman_region32_fini(&opaque);
  return opaque_output;
}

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
  if (!wlr_fbox_empty(&buffer->sampling_source_crop)) {
    *status = WLR_SCENE_DIRECT_SCANOUT_CROPPED;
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

bool wlr_scene_output_needs_redraw(struct wlr_scene_output* scene_output) {
  return !pixman_region32_empty(&scene_output->pending_commit_damage) || scene_output->gamma_lut_changed;
}

bool wlr_scene_output_needs_frame(struct wlr_scene_output* scene_output) {
  return scene_output->output->needs_frame || wlr_scene_output_needs_redraw(scene_output);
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

void render_background(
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

// Marks which effects draw in this frame's render list: persistent slots (and output effects) set
// `persistent_visible`, bounded transient slots set `transient_effects`. Returns whether an in-place slot is visible,
// the only thing that makes a pending capture differ from the display.
static bool scene_entries_classify_effects(
    struct render_data* data, const struct scene_output_effects* output_effects, bool persistent_effects,
    bool bounded_effects, bool capture_pending
) {
  bool in_place_visible = false;
  data->persistent_visible = false;
  if (persistent_effects) {
    for (int i = 0; i < data->entry_count; i++) {
      struct scene_animation* animation = effect_over_node(data->entries[i].node);
      if (animation == NULL || !animation->persistent) {
        continue;
      }
      data->persistent_visible = true;
      in_place_visible = animation->in_place;
      if (in_place_visible || !capture_pending) {
        break;
      }
    }
  }
  if (output_effects_active(output_effects)) {
    data->persistent_visible = true;
    in_place_visible = true;
  }
  if (bounded_effects && !data->transient_effects) {
    for (int i = 0; i < data->entry_count; i++) {
      const struct scene_animation* animation = effect_over_node(data->entries[i].node);
      if (animation != NULL && animation->bounded) {
        data->transient_effects = true;
        break;
      }
    }
  }
  return in_place_visible;
}

// Renders the frame's compositions: with `unfiltered_pass`, first the unfiltered capture (saved as the effect capture),
// then the display over it. Sets `capture_failed` when the capture could not be saved. Returns whether the software
// cursors are already drawn, which leaves the frame without output effects.
static bool scene_output_render_compositions(
    struct wlr_scene_output* scene_output, const struct wlr_scene_output_state_options* options,
    struct wlr_render_pass* render_pass, struct wlr_buffer* buffer, struct fx_gles_render_pass* fx_pass,
    struct render_data* data, struct scene_output_effects* output_effects, bool unfiltered_pass, bool capture_exclusion,
    bool* capture_failed
) {
  struct wlr_output* output = scene_output->output;
  bool cursors_drawn = false;
  if (unfiltered_pass) {
    struct render_data clean = *data;
    clean.effect_capture = true;
    clean.include_capture_effects = capture_exclusion && (output_effects == NULL || output_effects->in_capture);
    if (capture_exclusion) {
      *capture_failed = !render_capture_exclusion(&clean, options);
    } else {
      render_workspace_scene(options, &clean);
    }
    if (!*capture_failed) {
      render_output_effects(output_effects, &clean);
      *capture_failed = capture_exclusion && fx_pass->animation_failed;
    }
    wlr_output_add_software_cursors_to_render_pass(output, render_pass, &data->damage);
    render_output_zoom(output_effects, &clean);
    if (!*capture_failed && fx_render_pass_save_effect_capture(fx_pass)) {
      fx_pass->output_buffer->effect_capture_owner = scene_output;
      // Start the display composition from the background again.
      render_background(render_pass, scene_output->scene, buffer, &data->damage, WLR_RENDER_BLEND_MODE_NONE);
      data->sampled_earlier = true;
      render_workspace_scene(options, data);
    } else {
      *capture_failed |= capture_exclusion;
      if (capture_exclusion) {
        // A failed capture must not replace the local scene with the filtered
        // composition. Imports of this protected buffer will fail closed.
        fx_pass->animation_failed = false;
        render_background(render_pass, scene_output->scene, buffer, &data->damage, WLR_RENDER_BLEND_MODE_NONE);
        data->sampled_earlier = true;
        render_workspace_scene(options, data);
      } else {
        cursors_drawn = true;
      }
    }
  } else {
    render_workspace_scene(options, data);
  }
  return cursors_drawn;
}

// Whether the blur replaces every pixel well inside its box, whatever its window looks like.
static bool blur_entry_is_solid(const struct render_list_entry* entry, const struct render_data* data) {
  struct wlr_scene_blur* blur = wlr_scene_blur_from_node(entry->node);
  const struct scene_presentation map = scene_presentation_transform(entry->node);
  return blur->should_only_blur_bottom_layer
      && blur->alpha >= 1.0f
      && blur->strength >= 1.0f
      && !blur->has_shell_material
      && (wlr_box_empty(&blur->clipped_region.area) || blur->clipped_region.inside)
      && wlr_scene_node_get_clip_region(entry->node) == NULL
      && map.scale_x == 1
      && map.scale_y == 1
      && !node_in_drag_animation(entry->node)
      && (data->effects == NULL || effect_over_node(entry->node) == NULL);
}

// Narrows `solid` to where a masked blur is certain to pass its mask: the
// opaque part of the window it stands behind, at the window's own opacity.
static void blur_mask_solid_region(
    const struct render_list_entry* entry, const struct render_data* data, pixman_region32_t* solid
) {
  struct wlr_scene_blur* blur = wlr_scene_blur_from_node(entry->node);
  struct wlr_scene_buffer* mask = wlr_scene_blur_get_transparency_mask_source(blur);
  if (mask == NULL || blur->ignore_alpha <= 0.0f) {
    return;
  }
  // The mask is collected from the blur's own window.
  const struct wlr_scene_tree* tree = mask->node.parent;
  while (tree != NULL && tree != entry->node->parent) {
    tree = tree->node.parent;
  }
  int x, y;
  // Leave room for rounding in the mask's own format.
  if (tree == NULL
      || mask->buffer == NULL
      || mask->opacity < blur->ignore_alpha + 0.01f
      || !wlr_scene_node_coords(&mask->node, &x, &y)) {
    pixman_region32_clear(solid);
    return;
  }
  int width, height;
  scene_node_get_size(&mask->node, &width, &height);
  pixman_region32_t opaque;
  pixman_region32_init_rect(&opaque, 0, 0, width, height);
  if (!mask->buffer_is_opaque) {
    pixman_region32_intersect(&opaque, &opaque, &mask->opaque_region);
  }
  pixman_region32_translate(&opaque, x, y);
  scene_presentation_region(&mask->node, &opaque, false);
  pixman_region32_translate(&opaque, -data->logical.x, -data->logical.y);
  logical_to_buffer_coords(&opaque, data, false);
  // Filtering mixes in the neighbors of an edge pixel, so stay a source pixel away from anything else.
  const bool cropped = !wlr_fbox_empty(&mask->src_box);
  double source_width = cropped ? mask->src_box.width : mask->buffer->width;
  double source_height = cropped ? mask->src_box.height : mask->buffer->height;
  if (mask->transform & WL_OUTPUT_TRANSFORM_90) {
    const double swap = source_width;
    source_width = source_height;
    source_height = swap;
  }
  const struct scene_presentation map = scene_presentation_transform(&mask->node);
  const double stretch = fmax(width * map.scale_x / source_width, height * map.scale_y / source_height) * data->scale;
  const int inset = (int)ceil(fmax(stretch, 1));
  const pixman_box32_t* extents = pixman_region32_extents(solid);
  pixman_region32_t other;
  pixman_region32_init_rect(
      &other, extents->x1 - inset, extents->y1 - inset, extents->x2 - extents->x1 + 2 * inset,
      extents->y2 - extents->y1 + 2 * inset
  );
  pixman_region32_subtract(&other, &other, &opaque);
  wlr_region_expand(&other, &other, inset);
  pixman_region32_subtract(solid, solid, &other);
  pixman_region32_fini(&other);
  pixman_region32_fini(&opaque);
}

// Finds what kept blurs hide of the layers below their marker, which those
// layers and the background clear can then skip. Blurs that read the live
// target keep everything within their reach. Returns the marker's entry, or
// NULL when nothing is hidden.
static const struct render_list_entry* scene_output_covered_bottom(
    const struct render_data* data, const struct scene_blur_usage* usage, const struct fx_gles_render_pass* pass,
    pixman_region32_t* covered
) {
  const struct wlr_scene* scene = data->output->scene;
  if (!usage->has_optimized_consumer
      || !usage->has_optimized_marker
      || usage->has_dirty_optimized_marker
      || data->transient_effects
      || (data->effects != NULL && data->effects->backdrop > 0)
      || scene->background_color[3] < 1.0f
      || !fx_render_pass_has_usable_optimized_blur(pass, pass->fx_offscreen_buffers)) {
    return NULL;
  }
  pixman_region32_t live;
  pixman_region32_init(&live);
  const struct render_list_entry* marker = NULL;
  for (int i = 0; i < data->entry_count; i++) {
    const struct render_list_entry* entry = &data->entries[i];
    if (entry->node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR) {
      marker = entry;
      continue;
    }
    if (entry->node->type != WLR_SCENE_NODE_BLUR) {
      continue;
    }
    const struct wlr_scene_blur* blur = wlr_scene_blur_from_node(entry->node);
    struct blur_data effective;
    if (!scene_blur_node_effective(data->output->scene, blur, &effective)) {
      continue;
    }
    struct wlr_box box = {
        .x = entry->x - data->logical.x, .y = entry->y - data->logical.y, .width = blur->width, .height = blur->height
    };
    if (marker != NULL || !blur_entry_is_solid(entry, data)) {
      transform_node_box(&box, data, entry->node);
      const int reach = blur_data_calc_size(&effective) + 2;
      pixman_region32_union_rect(
          &live, &live, box.x - reach, box.y - reach, box.width + 2 * reach, box.height + 2 * reach
      );
      continue;
    }
    struct fx_corner_radii radii = blur->corners;
    if (blur->clipped_region.inside && !wlr_box_empty(&blur->clipped_region.area)) {
      const struct fx_corner_radii inner = blur->clipped_region.corners;
      radii = (struct fx_corner_radii){
          MAX(radii.top_left, inner.top_left), MAX(radii.top_right, inner.top_right),
          MAX(radii.bottom_right, inner.bottom_right), MAX(radii.bottom_left, inner.bottom_left)
      };
      struct wlr_box area = blur->clipped_region.area;
      area.x += box.x;
      area.y += box.y;
      if (!wlr_box_intersection(&box, &box, &area)) {
        continue;
      }
    }
    const int radius = MAX(MAX(radii.top_left, radii.top_right), MAX(radii.bottom_left, radii.bottom_right));
    const int corner = (int)ceilf(fx_smooth_corner_extent(radius, box.width, box.height) * data->scale);
    transform_node_box(&box, data, entry->node);
    // One pixel in, past antialiased and partially covered edges; the cross leaves the corners out.
    pixman_region32_t solid;
    pixman_region32_init(&solid);
    const int inset = 1 + corner;
    if (box.width > 2 && box.height > 2 * inset) {
      pixman_region32_union_rect(&solid, &solid, box.x + 1, box.y + inset, box.width - 2, box.height - 2 * inset);
    }
    if (box.height > 2 && box.width > 2 * inset) {
      pixman_region32_union_rect(&solid, &solid, box.x + inset, box.y + 1, box.width - 2 * inset, box.height - 2);
    }
    pixman_region32_t visible;
    pixman_region32_init(&visible);
    pixman_region32_copy(&visible, &entry->node->visible);
    pixman_region32_translate(&visible, -data->logical.x, -data->logical.y);
    logical_to_buffer_coords(&visible, data, false);
    if (scene_presentation_transform(entry->node).active) {
      // The visible region encloses a clip's fractional edge; the blur stops at the pixel that edge rounds to.
      scene_presentation_clip(entry->node, data, &visible);
    }
    pixman_region32_intersect(&solid, &solid, &visible);
    blur_mask_solid_region(entry, data, &solid);
    pixman_region32_union(covered, covered, &solid);
    pixman_region32_fini(&visible);
    pixman_region32_fini(&solid);
  }
  pixman_region32_subtract(covered, covered, &live);
  pixman_region32_fini(&live);
  return pixman_region32_not_empty(covered) ? marker : NULL;
}

static bool scene_output_build_state(
    struct wlr_scene_output* scene_output, struct wlr_output_state* state,
    const struct wlr_scene_output_state_options* options
) {
  // A batch leaves visibility and damage stale until it ends.
  assert(scene_output->scene->update_batch_depth == 0);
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
          && (effects == NULL || effects->backdrop == 0)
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
  const bool defer_scratch_retirement =
      options->defer_scratch_retirement && is_scene_blur_enabled(&scene_output->scene->blur_data);
  struct scene_blur_usage blur_usage = scene_entries_classify_blur(scene_output->scene, effects, list_data, list_len);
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

  const bool in_place_visible = scene_entries_classify_effects(
      &render_data, output_effects, persistent_effects, bounded_effects, capture_pending
  );
  // Kept border-effect results are buffers the size of their drawn box; an
  // output that shows no persistent effect has no use for them.
  if (persistent_effects && !render_data.persistent_visible) {
    scene_effects_drop_results(effects, output);
  }
  if (effects != NULL) {
    scene_effects_drop_unlisted_results(effects, output, render_data.entries, render_data.entry_count);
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
  // - There is only one entry in the render list, or the topmost entry is an
  //   opaque full-output buffer that hides every other entry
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
  } else if (list_len > 1 && !scene_entry_is_opaque_full_output(&render_data, &list_data[0])) {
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
        fx_scratch_end_frame(fbos, defer_scratch_retirement ? UINT32_MAX : FX_SCRATCH_IDLE_FRAME_LIMIT);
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

  // Nothing changed since the last committed composition, for example only
  // the cursor plane moved: present that buffer again. KMS still needs a
  // commit to move the plane, but composing an identical frame costs a render
  // pass and, on NVIDIA, a driver wait for it.
  struct wlr_swapchain* repeat_swapchain = options->swapchain != NULL ? options->swapchain : output->swapchain;
  if (scene_output->repeat_buffer != NULL
      // A newer composition that was never committed already consumed the ring damage.
      && scene_output->repeat_buffer == scene_output->composed_buffer
      && repeat_swapchain != NULL
      && wlr_swapchain_has_buffer(repeat_swapchain, scene_output->repeat_buffer)
      && pixman_region32_empty(&scene_output->pending_commit_damage)
      // Damage added to the ring alone, such as a requested full repaint,
      // must still be composed.
      && pixman_region32_empty(&scene_output->damage_ring.current)
      && (state->committed & ~WLR_OUTPUT_STATE_DAMAGE) == 0
      && !rebuild_optimized_blur
      // Screencopy and image capture wait for a freshly composed frame.
      && output->attach_render_locks == 0
      && !options->capture_sdr
      && !options->effect_capture_pending
      && !capture_exclusion
      && options->workspace_from == NULL
      && options->workspace_to == NULL
      && options->color_transform == scene_output->prev_supplied_color_transform
      && gamma_lut == scene_output->prev_gamma_lut_color_transform) {
    // A repeat renders nothing, as if no frame had come, so it leaves the
    // scratch pool alone: aging it here would evict the effect working set
    // while only the pointer moves, and the next composition would allocate
    // and import every buffer again.
    wlr_output_state_set_buffer(state, scene_output->repeat_buffer);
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
      && (is_scene_blur_enabled(&scene_output->scene->blur_data) || (effects != NULL && effects->backdrop > 0))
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
  fx_pass->defer_scratch_retirement = defer_scratch_retirement;
  fx_pass->output_buffer->capture_sdr = options->capture_sdr && fx_pass->has_color_transform;
  bool should_compensate_blur = scene_output_prepare_blur_damage(
      scene_output, state, buffer, fx_pass, &render_data, &blur_usage, fbos, rebuild_optimized_blur, &rebuild_box,
      blur_composition
  );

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

      // Opaque nodes above a live blur cannot replace the clear it samples underneath them.
      if (entry->node->type == WLR_SCENE_NODE_BLUR && blur_usage.has_live_consumer) {
        break;
      }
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

  pixman_region32_t covered;
  pixman_region32_init(&covered);
  if (!unfiltered_pass && !capture_exclusion) {
    render_data.covered_marker = scene_output_covered_bottom(&render_data, &blur_usage, fx_pass, &covered);
    if (render_data.covered_marker != NULL) {
      render_data.covered = &covered;
      pixman_region32_subtract(&background, &background, &covered);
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
  cursors_drawn = scene_output_render_compositions(
      scene_output, options, render_pass, buffer, fx_pass, &render_data, output_effects, unfiltered_pass,
      capture_exclusion, &capture_failed
  );
  render_data.covered = NULL;
  pixman_region32_fini(&covered);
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
    render_output_zoom(output_effects, &render_data);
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
  scene_output->composed_buffer = buffer;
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

struct wlr_render_pass*
wlr_scene_output_begin_final_pass(struct wlr_scene_output* scene_output, struct wlr_output_state* state) {
  struct wlr_output* output = scene_output->output;
  if (scene_output->combined_color_transform == NULL) {
    // An HDR output without a composed frame cannot safely display raw SDR pixels.
    return output->image_description == NULL ? wlr_output_begin_render_pass(output, state, NULL) : NULL;
  }

  if (!wlr_output_configure_primary_swapchain(output, state, &output->swapchain)) {
    return NULL;
  }
  struct wlr_buffer* buffer = wlr_swapchain_acquire(output->swapchain);
  if (buffer == NULL) {
    return NULL;
  }
  const struct wlr_buffer_pass_options options = {.color_transform = scene_output->combined_color_transform};
  struct wlr_render_pass* pass = fx_renderer_begin_output_buffer_pass(output, buffer, &options);
  if (pass != NULL) {
    wlr_output_state_set_buffer(state, buffer);
  }
  wlr_buffer_unlock(buffer);
  return pass;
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
