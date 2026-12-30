#include "render/fx_renderer/corner_shape.h"
#include "types/scene/effects.h"
#include "types/scene/presentation.h"
#include "types/scene/update.h"
#include "types/wlr_scene.h"
#include "umbrielfx/types/scene/blur.h"
#include "umbrielfx/types/scene/border.h"
#include "umbrielfx/types/scene/buffer.h"
#include "umbrielfx/types/scene/rect.h"
#include "umbrielfx/types/scene/shadow.h"
#include "umbrielfx/types/wlr_scene.h"

#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/param.h>

struct wlr_scene_border* wlr_scene_border_from_node(struct wlr_scene_node* node) {
  assert(node->type == WLR_SCENE_NODE_BORDER);
  struct wlr_scene_border* border = wl_container_of(node, border, node);
  return border;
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

struct wlr_scene_optimized_blur* wlr_scene_optimized_blur_from_node(struct wlr_scene_node* node) {
  assert(node->type == WLR_SCENE_NODE_OPTIMIZED_BLUR);
  struct wlr_scene_optimized_blur* blur_node = wl_container_of(node, blur_node, node);
  return blur_node;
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
    struct wlr_scene_border* border, int width, int height, float inner_width, float outer_width,
    struct clipped_region clipped_region, struct fx_corner_radii seam_corners, struct fx_corner_radii outer_corners
) {
  assert(width >= 0 && height >= 0);
  assert(isfinite(inner_width) && isfinite(outer_width) && inner_width >= 0.0f && outer_width >= 0.0f);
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

// Use one bar of apply_clip_region's transparent cross to keep damage simple.
// For a short rounded hole only the vertical bar may fit.
static struct wlr_box border_color_interior(struct wlr_scene_border* border, int x, int y) {
  struct wlr_box strip = border->clipped_region.area;
  const struct fx_corner_radii r = border->clipped_region.corners;
  const int top = fx_smooth_corner_extent(MAX(r.top_left, r.top_right), strip.width, strip.height);
  const int bottom = fx_smooth_corner_extent(MAX(r.bottom_left, r.bottom_right), strip.width, strip.height);
  if (strip.height > top + bottom) {
    strip.y += top;
    strip.height -= top + bottom;
  } else {
    const int left = fx_smooth_corner_extent(MAX(r.top_left, r.bottom_left), strip.width, strip.height);
    const int right = fx_smooth_corner_extent(MAX(r.top_right, r.bottom_right), strip.width, strip.height);
    strip.x += left;
    strip.width -= left + right;
  }
  if (wlr_box_empty(&strip)) {
    return (struct wlr_box){0};
  }

  strip.x += x;
  strip.y += y;
  const struct scene_presentation map = scene_presentation_transform(&border->node);
  if (!map.active) {
    return strip;
  }
  // Presentation scales the hole but not its radii. Only translations
  // preserve the strip, and only whole pixels inside it can be skipped.
  if (map.scale_x != 1 || map.scale_y != 1) {
    return (struct wlr_box){0};
  }
  const struct wlr_fbox presented = presentation_box(&strip, &map);
  return presentation_bounds(&presented, false);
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

  // Recoloring a border changes neither occlusion nor output membership. A batch
  // has stale visibility, though, and an effect can draw beyond the ring.
  struct wlr_scene_node* node = &border->node;
  struct wlr_scene* scene = scene_node_get_root(node);
  const struct scene_effects* effects = scene_effects_get(scene, false);
  if (scene->update_batch_depth > 0
      || (effects != NULL && !wl_list_empty(&effects->animations) && effect_over_node(node) != NULL)) {
    scene_node_update(node, NULL);
    return;
  }

  scene_node_note_update(node);
  int x, y;
  if (!wlr_scene_node_coords(node, &x, &y) || pixman_region32_empty(&node->visible)) {
    return;
  }

  const struct wlr_box strip = border_color_interior(border, x, y);
  if (wlr_box_empty(&strip)) {
    scene_damage_outputs(scene, &node->visible);
    return;
  }

  pixman_region32_t interior, damage;
  pixman_region32_init_rect(&interior, strip.x, strip.y, strip.width, strip.height);
  pixman_region32_init(&damage);
  pixman_region32_subtract(&damage, &node->visible, &interior);
  scene_damage_outputs(scene, &damage);
  pixman_region32_fini(&damage);
  pixman_region32_fini(&interior);
}

void wlr_scene_border_set_continuous_sampling(struct wlr_scene_border* border, bool enabled) {
  if (border->continuous_sampling == enabled) {
    return;
  }
  border->continuous_sampling = enabled;
  scene_node_update(&border->node, NULL);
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

void wlr_scene_shadow_set_clip_outset(struct wlr_scene_shadow* shadow, int outset) {
  if (shadow->clip_outset == outset) {
    return;
  }
  shadow->clip_outset = outset;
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

void wlr_scene_blur_set_shell_material(struct wlr_scene_blur* blur, const struct fx_shell_material* material) {
  blur->has_shell_material = material != NULL;
  blur->shell = material != NULL ? *material : (struct fx_shell_material){0};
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

void wlr_scene_blur_set_unmasked_box(struct wlr_scene_blur* blur, const struct wlr_box* box) {
  const struct wlr_box next = box != NULL ? *box : (struct wlr_box){0};
  if (wlr_box_equal(&blur->unmasked_box, &next)) {
    return;
  }
  blur->unmasked_box = next;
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
