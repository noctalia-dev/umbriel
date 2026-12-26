#include "types/scene/presentation.h"

#include "types/scene/clip.h"
#include "types/wlr_scene.h"
#include "umbrielfx/types/wlr_scene.h"

#include <assert.h>
#include <math.h>
#include <pixman.h>
#include <stdlib.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/util/addon.h>
#include <wlr/util/box.h>
#include <wlr/util/transform.h>

// Corrections live in addons to preserve the embedded wlroots scene structs' ABI.
struct scene_fractional_transform {
  struct wlr_addon addon;
  double x, y, scale_x, scale_y;
};

// Live corrections across every scene. Umbriel has one scene, so a process-wide
// count gates the ancestor walks without tracking scene membership.
static size_t fractional_transform_count;

static void scene_fractional_transform_destroy(struct wlr_addon* addon) {
  struct scene_fractional_transform* transform = wl_container_of(addon, transform, addon);
  assert(fractional_transform_count > 0);
  fractional_transform_count--;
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

struct scene_presentation scene_presentation_transform(struct wlr_scene_node* node) {
  struct scene_presentation map = {.scale_x = 1, .scale_y = 1};
  if (fractional_transform_count == 0) {
    return map;
  }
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

struct wlr_fbox presentation_box(const struct wlr_box* box, const struct scene_presentation* map) {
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

struct wlr_box presentation_bounds(const struct wlr_fbox* box, bool outward) {
  const int x = outward ? floor(box->x) : ceil(box->x);
  const int y = outward ? floor(box->y) : ceil(box->y);
  const int right = outward ? ceil(box->x + box->width) : floor(box->x + box->width);
  const int bottom = outward ? ceil(box->y + box->height) : floor(box->y + box->height);
  return (struct wlr_box){x, y, right > x ? right - x : 0, bottom > y ? bottom - y : 0};
}

void scene_presentation_region(struct wlr_scene_node* node, pixman_region32_t* region, bool outward) {
  const struct scene_presentation map = scene_presentation_transform(node);
  if (!map.active) {
    return;
  }
  int count;
  const pixman_box32_t* rects = pixman_region32_rectangles(region, &count);
  // One validation pass: a union per rectangle is quadratic, and an X11 shape can hold thousands of rows.
  pixman_box32_t* boxes = malloc(count * sizeof(*boxes));
  if (boxes == NULL) {
    count = 0;
  }
  for (int i = 0; i < count; ++i) {
    const struct wlr_box box = {rects[i].x1, rects[i].y1, rects[i].x2 - rects[i].x1, rects[i].y2 - rects[i].y1};
    const struct wlr_fbox presented = presentation_box(&box, &map);
    const struct wlr_box bounds = presentation_bounds(&presented, outward);
    boxes[i] = (pixman_box32_t){bounds.x, bounds.y, bounds.x + bounds.width, bounds.y + bounds.height};
  }
  pixman_region32_fini(region);
  pixman_region32_init_rects(region, boxes, count);
  free(boxes);
}

void scene_presentation_bounds(struct wlr_scene_node* node, struct wlr_box* box) {
  const struct scene_presentation map = scene_presentation_transform(node);
  if (!map.active) {
    return;
  }
  const struct wlr_fbox presented = presentation_box(box, &map);
  *box = presentation_bounds(&presented, true);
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
    fractional_transform_count++;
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

void transform_node_box(struct wlr_box* box, const struct render_data* data, struct wlr_scene_node* node) {
  const struct scene_presentation map = scene_presentation_transform(node);
  // Adjacent layout boxes share rounded edges. A popup has no shared
  // edges, so a change of position must not add or remove a row or column.
  const bool independent = node->type == WLR_SCENE_NODE_BUFFER && wlr_scene_buffer_from_node(node)->independent_size;
  if (!map.active && !independent) {
    transform_output_box(box, data);
    return;
  }
  if (independent && !map.active) {
    const int width = round(box->width * data->scale);
    const int height = round(box->height * data->scale);
    *box = (struct wlr_box){
        box->x + box->width == data->logical.width ? data->trans_width - width : round(box->x * data->scale),
        box->y + box->height == data->logical.height ? data->trans_height - height : round(box->y * data->scale),
        width,
        height,
    };
  } else {
    const struct wlr_fbox presented = node_output_box(box, data, &map);
    const int x = round(presented.x);
    const int y = round(presented.y);
    *box = (struct wlr_box){
        x,
        y,
        round(presented.x + presented.width) - x,
        round(presented.y + presented.height) - y,
    };
  }
  wlr_box_transform(box, box, wlr_output_transform_invert(data->transform), data->trans_width, data->trans_height);
  box->x += data->capture_x;
  box->y += data->capture_y;
}

struct wlr_fbox node_sampling_box(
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

struct wlr_fbox node_region_sampling_box(
    const struct wlr_box* box, const struct render_data* data, struct wlr_scene_node* node, bool continuous
) {
  const struct scene_presentation presentation = scene_presentation_transform(node);
  struct wlr_fbox sampled = node_output_box(box, data, &presentation);
  if (!continuous) {
    // Static buffers fit their snapped source to these same raster bounds.
    sampled.width = round(sampled.x + sampled.width) - round(sampled.x);
    sampled.height = round(sampled.y + sampled.height) - round(sampled.y);
    sampled.x = round(sampled.x);
    sampled.y = round(sampled.y);
  }
  wlr_fbox_transform(
      &sampled, &sampled, wlr_output_transform_invert(data->transform), data->trans_width, data->trans_height
  );
  sampled.x += data->capture_x;
  sampled.y += data->capture_y;
  return sampled;
}

void scene_presentation_clip(struct wlr_scene_node* node, const struct render_data* data, pixman_region32_t* region) {
  int lx, ly;
  wlr_scene_node_coords(node, &lx, &ly);
  for (; node != NULL; node = node->parent != NULL ? &node->parent->node : NULL) {
    pixman_region32_t logical;
    pixman_region32_init(&logical);
    if (scene_node_logical_clip(node, lx, ly, &logical)) {
      int count;
      const pixman_box32_t* rects = pixman_region32_rectangles(&logical, &count);
      pixman_box32_t* boxes = malloc(count * sizeof(*boxes));
      if (boxes == NULL) {
        count = 0;
      }
      for (int i = 0; i < count; ++i) {
        struct wlr_box box = {
            rects[i].x1 - data->logical.x,
            rects[i].y1 - data->logical.y,
            rects[i].x2 - rects[i].x1,
            rects[i].y2 - rects[i].y1,
        };
        transform_node_box(&box, data, node);
        boxes[i] = (pixman_box32_t){box.x, box.y, box.x + box.width, box.y + box.height};
      }
      pixman_region32_t physical;
      pixman_region32_init_rects(&physical, boxes, count);
      free(boxes);
      pixman_region32_intersect(region, region, &physical);
      pixman_region32_fini(&physical);
    }
    pixman_region32_fini(&logical);
    lx -= node->x;
    ly -= node->y;
  }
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
void scene_buffer_sampling_source(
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
