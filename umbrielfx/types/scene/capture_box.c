#include "types/scene/capture_box.h"

#include "render/fx_renderer/effect.h"
#include "render/fx_renderer/fx_renderer.h"
#include "types/scene/effects.h"
#include "umbrielfx/render/pass.h"

#include <math.h>
#include <sys/param.h>
#include <wlr/util/region.h>

struct wlr_box box_union(struct wlr_box a, struct wlr_box b) {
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

struct wlr_box region_to_buffer_box(const pixman_region32_t* bounds, int expand, const struct render_data* data) {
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

static int round_capture_extent(int extent) { return (extent + 127) / 128 * 128; }

// Size the capture before clipping it to the target so crossing an output edge doesn't resize the buffer.
struct wlr_box animation_capture_box(
    const struct render_data* data, struct scene_animation* animation, struct wlr_box box, bool shadow
) {
  const struct fx_gles_render_pass* pass = fx_get_render_pass(data->render_pass);
  const int target_w = pass->buffer->buffer->width, target_h = pass->buffer->buffer->height;
  const struct wlr_box target = {.width = target_w, .height = target_h};
  struct wlr_box clipped;
  if (!wlr_box_intersection(&clipped, &box, &target)) {
    return (struct wlr_box){0};
  }
  const struct fx_effect_shader* close = animation != NULL ? animation->shaders[FX_SLOT_WINDOWS_OUT] : NULL;
  if (close != NULL && close->shape_preserving && close->renderer == pass->buffer->renderer) {
    // Keep the largest extent on each axis so shrinking doesn't require new scratch buffers.
    // The transition spans outputs, so compare sizes before output rotation and scaling.
    struct close_capture_size* size = shadow ? &animation->close_shadow : &animation->close_content;
    const bool rotated = data->transform & WL_OUTPUT_TRANSFORM_90;
    const double scale = data->scale;
    size->width = fmax(size->width, (rotated ? box.height : box.width) / scale);
    size->height = fmax(size->height, (rotated ? box.width : box.height) / scale);
    const int width = (int)lround((rotated ? size->height : size->width) * scale);
    const int height = (int)lround((rotated ? size->width : size->height) * scale);
    box.x -= (width - box.width) / 2;
    box.y -= (height - box.height) / 2;
    box.width = width;
    box.height = height;
  }
  const int w = MIN(round_capture_extent(box.width), target_w);
  const int h = MIN(round_capture_extent(box.height), target_h);
  const int x = MIN(MAX(box.x, 0), target_w - w);
  const int y = MIN(MAX(box.y, 0), target_h - h);
  return (struct wlr_box){.x = x, .y = y, .width = w, .height = h};
}

bool drag_offscreen_capture_box(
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

void init_capture_render_data(struct render_data* capture, const struct render_data* data, const struct wlr_box* box) {
  *capture = *data;
  capture->capture_x -= box->x;
  capture->capture_y -= box->y;
  pixman_region32_init(&capture->damage);
  pixman_region32_copy(&capture->damage, &data->damage);
  pixman_region32_translate(&capture->damage, -box->x, -box->y);
  pixman_region32_intersect_rect(&capture->damage, &capture->damage, 0, 0, box->width, box->height);
}
