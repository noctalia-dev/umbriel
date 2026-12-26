#include "types/scene/presentation.h"

#include "types/scene/clip.h"
#include "types/wlr_scene.h"
#include "umbrielfx/types/wlr_scene.h"

#include <assert.h>
#include <math.h>
#include <pixman.h>
#include <stdlib.h>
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

static double presentation_coord(int coord, double scale, double offset) { return coord * scale + offset; }

struct wlr_fbox presentation_box(const struct wlr_box* box, const struct scene_presentation* map) {
  return (struct wlr_fbox){
      .x = presentation_coord(box->x, map->scale_x, map->x),
      .y = presentation_coord(box->y, map->scale_y, map->y),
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
    struct wlr_box bounds = presentation_bounds(&presented, outward);
    // Pure integer-pixel translation rounds the resting box and the offset separately,
    // so e.g. R=2, m=2, s=1.25 reaches round(2*1.25)+round(2*1.25)=6 rather than 5.
    if (outward && map.scale_x == 1.0 && map.scale_y == 1.0 && bounds.width > 0 && bounds.height > 0) {
      bounds.x -= 1;
      bounds.y -= 1;
      bounds.width += 2;
      bounds.height += 2;
    }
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
  if (map.scale_x == 1.0 && map.scale_y == 1.0 && box->width > 0 && box->height > 0) {
    box->x -= 1;
    box->y -= 1;
    box->width += 2;
    box->height += 2;
  }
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

struct node_output_edges {
  double x, y, right, bottom;
};

static struct node_output_edges node_output_edges(
    const struct wlr_box* box, const struct render_data* data, const struct scene_presentation* presentation
) {
  const double x_logical =
      presentation_coord(box->x + data->logical.x, presentation->scale_x, presentation->x) - data->logical.x;
  const double y_logical =
      presentation_coord(box->y + data->logical.y, presentation->scale_y, presentation->y) - data->logical.y;
  // Compute far edges from logical right/bottom before scaling so touching
  // logical boxes (A.x + A.width == B.x) produce identical round() inputs.
  const double right_logical =
      presentation_coord(box->x + box->width + data->logical.x, presentation->scale_x, presentation->x)
      - data->logical.x;
  const double bottom_logical =
      presentation_coord(box->y + box->height + data->logical.y, presentation->scale_y, presentation->y)
      - data->logical.y;
  const bool touches_right = box->width > 0 && right_logical == data->logical.width;
  const bool touches_bottom = box->height > 0 && bottom_logical == data->logical.height;
  // Match transform_output_box's last output pixel for both coverage and sampling.
  return (struct node_output_edges){
      .x = x_logical * data->scale,
      .y = y_logical * data->scale,
      .right = touches_right ? data->trans_width : right_logical * data->scale,
      .bottom = touches_bottom ? data->trans_height : bottom_logical * data->scale,
  };
}

static struct wlr_fbox node_output_box(
    const struct wlr_box* box, const struct render_data* data, const struct scene_presentation* presentation
) {
  const struct node_output_edges edges = node_output_edges(box, data, presentation);
  return (struct wlr_fbox){
      .x = edges.x,
      .y = edges.y,
      .width = edges.right - edges.x,
      .height = edges.bottom - edges.y,
  };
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
  } else if (map.active && map.scale_x == 1.0 && map.scale_y == 1.0) {
    // Pure translation shifts the static integer physical box by a single shared
    // physical-pixel delta so sizes stay invariant and adjacent tiles stay sealed.
    const int tx = round(map.x * data->scale);
    const int ty = round(map.y * data->scale);
    if (independent) {
      const int width = round(box->width * data->scale);
      const int height = round(box->height * data->scale);
      *box = (struct wlr_box){
          (box->x + box->width == data->logical.width ? data->trans_width - width : (int)round(box->x * data->scale))
              + tx,
          (box->y + box->height == data->logical.height ? data->trans_height - height
                                                        : (int)round(box->y * data->scale))
              + ty,
          width,
          height,
      };
    } else {
      const bool touches_right = box->width > 0 && box->x + box->width == data->logical.width;
      const bool touches_bottom = box->height > 0 && box->y + box->height == data->logical.height;
      const int x0 = round(box->x * data->scale);
      const int y0 = round(box->y * data->scale);
      const int r0 = touches_right ? data->trans_width : round((box->x + box->width) * data->scale);
      const int b0 = touches_bottom ? data->trans_height : round((box->y + box->height) * data->scale);
      *box = (struct wlr_box){x0 + tx, y0 + ty, r0 - x0, b0 - y0};
    }
  } else {
    const struct node_output_edges edges = node_output_edges(box, data, &map);
    const int x = round(edges.x);
    const int y = round(edges.y);
    *box = (struct wlr_box){
        x,
        y,
        (int)round(edges.right) - x,
        (int)round(edges.bottom) - y,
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
