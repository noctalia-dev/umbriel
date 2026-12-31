#include "types/scene/render_fx_nodes.h"

#include "render/fx_renderer/corner_shape.h"
#include "render/fx_renderer/effect.h"
#include "render/fx_renderer/fx_renderer.h"
#include "types/scene/blur_damage.h"
#include "types/scene/clip.h"
#include "types/scene/effects.h"
#include "types/scene/live_blur_cache.h"
#include "types/scene/presentation.h"
#include "types/scene/workspace_render.h"
#include "types/wlr_scene.h"
#include "umbrielfx/render/pass.h"
#include "umbrielfx/types/scene/blur.h"
#include "umbrielfx/types/scene/border.h"
#include "umbrielfx/types/scene/clip.h"
#include "umbrielfx/types/scene/shadow.h"
#include "umbrielfx/types/wlr_scene.h"

#include <math.h>
#include <pixman.h>
#include <stdlib.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/util/region.h>
#include <wlr/util/transform.h>

struct blur_mask_collector {
  const struct render_data* data;
  const pixman_region32_t* render_region;
  int origin_x;
  int origin_y;
  struct wlr_surface* root_surface;
  struct fx_render_texture_options* items;
  size_t count;
  size_t cap;
  struct wlr_box* clip_boxes;
  float* opacities;
  // Mask threshold, and the output pixels collected buffers fill with alpha at or above it.
  float ignore_alpha;
  pixman_region32_t opaque_cover;
};

void scene_buffer_mask_pass_region(
    struct wlr_scene_buffer* buffer, struct wlr_texture* tex, const struct render_data* data, int x, int y,
    float ignore_alpha, pixman_region32_t* pass
) {
  if (buffer->opacity < ignore_alpha) {
    return;
  }
  struct wlr_box dst = {.x = x - data->logical.x, .y = y - data->logical.y};
  scene_node_get_size(&buffer->node, &dst.width, &dst.height);
  const int width = dst.width, height = dst.height;
  transform_node_box(&dst, data, &buffer->node);
  const pixman_box32_t content = {0, 0, width, height};
  // An opaque region vouches only for the content it shows: a source box cropping the buffer lets the bilinear edge
  // blend in texels outside it.
  const struct wlr_fbox* src = &buffer->src_box;
  const bool uncropped =
      wlr_fbox_empty(src) || (src->x == 0 && src->y == 0 && src->width == tex->width && src->height == tex->height);
  if (!fx_get_texture(tex)->has_alpha
      || (uncropped && pixman_region32_contains_rectangle(&buffer->opaque_region, &content) == PIXMAN_REGION_IN)) {
    pixman_region32_union_rect(pass, pass, dst.x, dst.y, dst.width, dst.height);
    return;
  }
  pixman_region32_t opaque;
  pixman_region32_init(&opaque);
  pixman_region32_intersect_rect(&opaque, &buffer->opaque_region, 0, 0, width, height);
  if (pixman_region32_empty(&opaque)) {
    pixman_region32_fini(&opaque);
    return;
  }
  // Filtering mixes in the neighbors of an edge pixel, so stay a source pixel away from anything else.
  double source_width = wlr_fbox_empty(src) ? tex->width : src->width;
  double source_height = wlr_fbox_empty(src) ? tex->height : src->height;
  if (buffer->transform & WL_OUTPUT_TRANSFORM_90) {
    const double swap = source_width;
    source_width = source_height;
    source_height = swap;
  }
  const struct scene_presentation map = scene_presentation_transform(&buffer->node);
  const double stretch = fmax(width * map.scale_x / source_width, height * map.scale_y / source_height) * data->scale;
  const int inset = (int)ceil(fmax(stretch, 1));
  // Rounding everything else outward keeps partly covered pixels out at a fractional scale.
  const int outside = uncropped ? 0 : 1;
  pixman_region32_t other;
  pixman_region32_init_rect(&other, -outside, -outside, width + 2 * outside, height + 2 * outside);
  pixman_region32_subtract(&other, &other, &opaque);
  pixman_region32_translate(&other, x, y);
  scene_presentation_region(&buffer->node, &other, true);
  pixman_region32_translate(&other, -data->logical.x, -data->logical.y);
  logical_to_buffer_coords(&other, data, false);
  wlr_region_expand(&other, &other, inset);
  pixman_region32_fini(&opaque);
  pixman_region32_init_rect(&opaque, dst.x, dst.y, dst.width, dst.height);
  pixman_region32_subtract(&opaque, &opaque, &other);
  pixman_region32_union(pass, pass, &opaque);
  pixman_region32_fini(&other);
  pixman_region32_fini(&opaque);
}

struct blur_region_sample {
  struct wlr_texture* texture;
  struct wlr_box surface_box;
  // The region texture's bounds in render-buffer pixel coordinates.
  struct wlr_fbox output_box;
  enum wl_output_transform output_transform;
};

// A viewport can stretch a single texel across several outputs. Keep the request's
// logical resolution and limit a large virtual grid to the visible part plus filter support.
static int viewport_region_bounds(double origin, double length, int output, int grid, int* start) {
  const double scale = grid / length;
  *start = fmin(grid, fmax(0, floor(-origin * scale) - 1));
  const int end = fmin(grid, fmax(0, ceil((output - origin) * scale) + 1));
  return end - *start;
}

static void prepare_blur_region_sample(
    struct wlr_scene_blur* blur, const struct render_data* data, struct wlr_scene_buffer* mask, struct wlr_box client,
    struct wlr_box logical, const struct wlr_box* request, struct blur_region_sample* sample
) {
  struct wlr_scene_node* sample_node = mask != NULL ? &mask->node : &blur->node;
  if (wlr_box_empty(&logical) || wlr_box_empty(&client)) {
    return;
  }
  sample->surface_box = logical;
  transform_node_box(&sample->surface_box, data, sample_node);
  struct wlr_fbox source = {.width = client.width, .height = client.height};
  struct wlr_fbox snapped_source = source;
  struct wlr_fbox clamp = {0};
  if (mask != NULL) {
    // The surface texture can be unavailable after renderer recovery. Only its geometry is needed.
    source = mask->src_box;
    if (wlr_fbox_empty(&source)) {
      source = (struct wlr_fbox){.width = mask->buffer_width, .height = mask->buffer_height};
    }
    enum wl_output_transform transform = wlr_output_transform_invert(mask->transform);
    transform = wlr_output_transform_compose(transform, data->transform);
    scene_buffer_sampling_source(mask, sample->surface_box, transform, &snapped_source, &clamp);
    wlr_fbox_transform(&source, &source, mask->transform, mask->buffer_width, mask->buffer_height);
    wlr_fbox_transform(&snapped_source, &snapped_source, mask->transform, mask->buffer_width, mask->buffer_height);
    if (!wlr_fbox_empty(&clamp)) {
      wlr_fbox_transform(&clamp, &clamp, mask->transform, mask->buffer_width, mask->buffer_height);
    }
  }
  if (wlr_box_empty(&sample->surface_box)) {
    return;
  }

  const struct wlr_box* surface = &sample->surface_box;
  struct wlr_fbox destination = {surface->x, surface->y, surface->width, surface->height};
  if (mask != NULL && mask->continuous_sampling) {
    const struct scene_presentation presentation = scene_presentation_transform(sample_node);
    destination = node_sampling_box(&logical, data, &presentation);
  }
  destination.x -= data->capture_x;
  destination.y -= data->capture_y;
  int width = data->trans_width, height = data->trans_height;
  wlr_output_transform_coords(data->transform, &width, &height);
  wlr_fbox_transform(&destination, &destination, data->transform, width, height);

  struct wlr_box bounds = {clamp.x, clamp.y, clamp.width, clamp.height};
  if (wlr_fbox_empty(&clamp)) {
    bounds.x = round(source.x);
    bounds.y = round(source.y);
    bounds.width = round(source.x + source.width) - bounds.x;
    bounds.height = round(source.y + source.height) - bounds.y;
  }
  // Use the committed geometry here. A compositor resize stretches both the surface
  // and its mask, even if the temporary destination is larger than the buffer.
  const double grid_width = round((double)request->width * logical.width / client.width);
  const double grid_height = round((double)request->height * logical.height / client.height);
  if (round(source.width) < grid_width) {
    source.x = snapped_source.x = 0;
    source.width = snapped_source.width = fmin(grid_width, fmax(data->trans_width, round(destination.width)));
    bounds.width = viewport_region_bounds(destination.x, destination.width, data->trans_width, source.width, &bounds.x);
  }
  if (round(source.height) < grid_height) {
    source.y = snapped_source.y = 0;
    source.height = snapped_source.height = fmin(grid_height, fmax(data->trans_height, round(destination.height)));
    bounds.height =
        viewport_region_bounds(destination.y, destination.height, data->trans_height, source.height, &bounds.y);
  }
  if (snapped_source.width <= 0 || snapped_source.height <= 0) {
    return;
  }

  // Express client geometry in the surface's source texels. A cropped or inset buffer
  // can cover only part of the client, and only whole texels inside its clamp are owned.
  const struct wlr_fbox raster = {
      source.x + (client.x - logical.x) * source.width / logical.width,
      source.y + (client.y - logical.y) * source.height / logical.height,
      client.width * source.width / logical.width,
      client.height * source.height / logical.height,
  };
  struct wlr_box texture_box;
  sample->texture = scene_blur_region_texture(blur, data->output->output->renderer, &raster, &bounds, &texture_box);
  if (sample->texture == NULL) {
    return;
  }

  // Fit the cropped mask through the same snapped source extent used by the surface draw.
  const double scale_x = destination.width / snapped_source.width;
  const double scale_y = destination.height / snapped_source.height;
  const struct wlr_fbox raster_box = {
      destination.x + (texture_box.x - snapped_source.x) * scale_x,
      destination.y + (texture_box.y - snapped_source.y) * scale_y,
      texture_box.width * scale_x,
      texture_box.height * scale_y,
  };
  wlr_fbox_transform(
      &sample->output_box, &raster_box, wlr_output_transform_invert(data->transform), data->trans_width,
      data->trans_height
  );
  sample->output_box.x += data->capture_x;
  sample->output_box.y += data->capture_y;
  sample->output_transform = data->transform;
}

static void collect_blur_mask_buffer(struct wlr_scene_buffer* buffer, int sx, int sy, void* user_data) {
  struct blur_mask_collector* col = user_data;
  if (col->root_surface != NULL) {
    struct wlr_scene_surface* scene_surface = wlr_scene_surface_try_from_buffer(buffer);
    if (scene_surface == NULL || wlr_surface_get_root_surface(scene_surface->surface) != col->root_surface) {
      return;
    }
  }
  struct wlr_texture* tex = scene_buffer_get_texture(buffer, col->data->output->output->renderer);
  if (tex == NULL) {
    return;
  }
  if (col->count == col->cap) {
    size_t new_cap = col->cap == 0 ? 4 : col->cap * 2;
    struct fx_render_texture_options* new_items = realloc(col->items, new_cap * sizeof(*new_items));
    struct wlr_box* new_boxes = realloc(col->clip_boxes, new_cap * sizeof(*new_boxes));
    float* new_opacities = realloc(col->opacities, new_cap * sizeof(*new_opacities));
    if (new_items == NULL || new_boxes == NULL || new_opacities == NULL) {
      free(new_items != NULL ? new_items : col->items);
      free(new_boxes != NULL ? new_boxes : col->clip_boxes);
      free(new_opacities != NULL ? new_opacities : col->opacities);
      col->items = NULL;
      col->clip_boxes = NULL;
      col->opacities = NULL;
      col->count = 0;
      col->cap = 0;
      return;
    }
    col->items = new_items;
    col->clip_boxes = new_boxes;
    col->opacities = new_opacities;
    col->cap = new_cap;
  }
  struct wlr_box buf_dst = {
      .x = col->origin_x + sx - col->data->logical.x,
      .y = col->origin_y + sy - col->data->logical.y,
  };
  scene_node_get_size(&buffer->node, &buf_dst.width, &buf_dst.height);
  transform_node_box(&buf_dst, col->data, &buffer->node);
  enum wl_output_transform buf_transform = wlr_output_transform_invert(buffer->transform);
  buf_transform = wlr_output_transform_compose(buf_transform, col->data->transform);
  scene_buffer_mask_pass_region(
      buffer, tex, col->data, col->origin_x + sx, col->origin_y + sy, col->ignore_alpha, &col->opaque_cover
  );
  const size_t idx = col->count++;
  col->clip_boxes[idx] = buf_dst;
  col->opacities[idx] = buffer->opacity;
  col->items[idx] = (struct fx_render_texture_options){
      .base =
          (struct wlr_render_texture_options){
              .texture = tex,
              .src_box = buffer->src_box,
              .dst_box = buf_dst,
              .transform = buf_transform,
              .clip = col->render_region,
              .alpha = &col->opacities[idx],
              .filter_mode = WLR_SCALE_FILTER_BILINEAR,
              .blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
          },
      .clip_box = &col->clip_boxes[idx],
      .corners = {0},
      .discard_transparent = false,
  };
}

// Narrows the opaque cover to the pixels the mask passes for certain. The mask draws apply the blur's clipped
// region, whose anti-aliased rounded edge can drop a covered pixel below the threshold: only the part of the clip
// that the edge leaves at full coverage counts, which excludes a square at each corner.
static void blur_mask_pass_region(
    pixman_region32_t* pass, const pixman_region32_t* cover, const struct clipped_fregion* clipped_region
) {
  pixman_region32_copy(pass, cover);
  if (!clipped_fregion_is_valid(clipped_region)) {
    return;
  }
  const struct wlr_box* area = &clipped_region->area;
  if (!clipped_region->inside) {
    pixman_region32_t hole;
    pixman_region32_init_rect(&hole, area->x, area->y, area->width, area->height);
    pixman_region32_subtract(pass, pass, &hole);
    pixman_region32_fini(&hole);
    return;
  }
  pixman_region32_intersect_rect(pass, pass, area->x, area->y, area->width, area->height);
  const struct fx_corner_fradii* c = &clipped_region->corners;
  const float radius = fmaxf(fmaxf(c->top_left, c->top_right), fmaxf(c->bottom_left, c->bottom_right));
  const int r = fx_smooth_corner_extent((int)ceilf(radius), area->width, area->height);
  if (r <= 0) {
    return;
  }
  pixman_region32_t corners;
  pixman_region32_init_rects(
      &corners,
      (pixman_box32_t[]){
          {area->x, area->y, area->x + r, area->y + r},
          {area->x + area->width - r, area->y, area->x + area->width, area->y + r},
          {area->x, area->y + area->height - r, area->x + r, area->y + area->height},
          {area->x + area->width - r, area->y + area->height - r, area->x + area->width, area->y + area->height},
      },
      4
  );
  pixman_region32_subtract(pass, pass, &corners);
  pixman_region32_fini(&corners);
}

void render_border_entry(
    const struct render_list_entry* entry, const struct render_data* data, const struct wlr_box* node_box,
    pixman_region32_t* render_region
) {
  struct wlr_scene_node* node = entry->node;
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(data->render_pass);
  const int x = entry->x - data->logical.x;
  const int y = entry->y - data->logical.y;
  struct wlr_box dst_box = *node_box;
  struct wlr_scene_border* scene_border = wlr_scene_border_from_node(node);
  struct wlr_box border_clipped_region_box = scene_border->clipped_region.area;
  struct fx_corner_radii border_clipped_corners = scene_border->clipped_region.corners;
  struct fx_corner_radii border_seam_corners = scene_border->seam_corners;
  struct fx_corner_radii border_outer_corners = scene_border->outer_corners;

  border_clipped_region_box.x += x;
  border_clipped_region_box.y += y;
  struct wlr_fbox sampling_hole = {0};
  const struct scene_presentation presentation = scene_presentation_transform(node);
  const bool continuous = scene_border->continuous_sampling;
  if (continuous) {
    if (!wlr_box_empty(&border_clipped_region_box)) {
      sampling_hole = node_sampling_box(&border_clipped_region_box, data, &presentation);
    }
    const struct wlr_box logical_dst = {
        .x = x,
        .y = y,
        .width = scene_border->width,
        .height = scene_border->height,
    };
    const struct wlr_fbox continuous_dst = node_sampling_box(&logical_dst, data, &presentation);
    dst_box = presentation_bounds(&continuous_dst, true);
  }
  transform_node_box(&border_clipped_region_box, data, node);
  fx_corner_radii_transform(data->transform, &border_clipped_corners);
  fx_corner_radii_transform(data->transform, &border_seam_corners);
  fx_corner_radii_transform(data->transform, &border_outer_corners);

  fx_render_pass_add_border(
      fx_pass,
      &(struct fx_render_border_options){
          .box = dst_box,
          .clip = render_region,
          .clipped_region =
              {
                  .area = border_clipped_region_box,
                  .corners = fx_corner_radii_scale(border_clipped_corners, data->scale),
              },
          .sampling_hole = sampling_hole,
          .seam_corners = fx_corner_radii_scale(border_seam_corners, data->scale),
          .outer_corners = fx_corner_radii_scale(border_outer_corners, data->scale),
          .inner_width = scene_border->inner_width * data->scale,
          .outer_width = scene_border->outer_width * data->scale,
          .inner_color =
              {
                  .r = scene_border->inner_color[0],
                  .g = scene_border->inner_color[1],
                  .b = scene_border->inner_color[2],
                  .a = scene_border->inner_color[3],
              },
          .outer_color = {
              .r = scene_border->outer_color[0],
              .g = scene_border->outer_color[1],
              .b = scene_border->outer_color[2],
              .a = scene_border->outer_color[3],
          },
      }
  );
}

struct clipped_fregion
shadow_clip_shape(struct wlr_scene_shadow* shadow, const struct render_data* data, int x, int y) {
  // Node relative -> Root relative
  struct wlr_box area = shadow->clipped_region.area;
  area.x += x;
  area.y += y;
  transform_node_box(&area, data, &shadow->node);
  struct fx_corner_radii corners = shadow->clipped_region.corners;
  fx_corner_radii_transform(data->transform, &corners);
  return (struct clipped_fregion){
      .area = area,
      .corners = fx_corner_radii_scale(corners, data->scale),
      .inside = shadow->clipped_region.inside,
  };
}

void render_shadow_entry(
    const struct render_list_entry* entry, const struct render_data* data, const struct wlr_box* node_box,
    pixman_region32_t* render_region
) {
  struct wlr_scene_node* node = entry->node;
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(data->render_pass);
  const int x = entry->x - data->logical.x;
  const int y = entry->y - data->logical.y;
  struct wlr_scene_shadow* scene_shadow = wlr_scene_shadow_from_node(node);

  // Preserve the caster offset before snapping the shared content anchor.
  const struct scene_presentation presentation = scene_presentation_transform(node);
  struct wlr_box hole = scene_shadow->clipped_region.area;
  hole.x += x;
  hole.y += y;
  const struct wlr_fbox continuous_hole = node_sampling_box(&hole, data, &presentation);
  const struct wlr_box caster = {
      .x = x,
      .y = y,
      .width = scene_shadow->width,
      .height = scene_shadow->height,
  };
  const struct wlr_fbox continuous_caster = node_sampling_box(&caster, data, &presentation);

  struct fx_render_box_shadow_options shadow_options = {
      .clip_outset = scene_shadow->clip_outset * data->scale,
      .offset_x = continuous_caster.x + continuous_caster.width * 0.5 - continuous_hole.x - continuous_hole.width * 0.5,
      .offset_y =
          continuous_caster.y + continuous_caster.height * 0.5 - continuous_hole.y - continuous_hole.height * 0.5,
      .box = *node_box,
      .clipped_region = shadow_clip_shape(scene_shadow, data, x, y),
      .blur_sigma = scene_shadow->blur_sigma * data->scale,
      .corner_radius = scene_shadow->corner_radius * data->scale,
      .color =
          {
              .r = scene_shadow->color[0],
              .g = scene_shadow->color[1],
              .b = scene_shadow->color[2],
              .a = scene_shadow->color[3],
          },
      .clip = render_region,
  };
  fx_render_pass_add_box_shadow(fx_pass, &shadow_options);
}

void render_optimized_blur_entry(
    const struct render_list_entry* entry, const struct render_data* data, const struct wlr_box* dst_box
) {
  struct wlr_scene* scene = data->output->scene;
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(data->render_pass);
  if (!data->has_optimized_blur_consumer || (data->capture_exclusion && data->effect_capture)) {
    return;
  }
  struct wlr_scene_optimized_blur* scene_blur = wlr_scene_optimized_blur_from_node(entry->node);
  // Re-render the optimized blur buffer when needed. Retry rendering
  // until there's a visible blur_node. A stale cache waits for a dirty mark.
  if (fx_pass->has_blur && is_scene_blur_enabled(&scene->blur_data) && scene_blur->dirty) {
    const float opacity = 1.0f;
    enum wl_output_transform transform = wlr_output_transform_invert(data->transform);
    transform = wlr_output_transform_compose(transform, data->transform);
    struct fx_render_blur_pass_options blur_options = {
        .tex_options =
            {.base =
                 {
                     .transform = transform,
                     .alpha = &opacity,
                     .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
                     .dst_box = *dst_box,
                 },
             .clip_box = dst_box,
             .discard_transparent = false,
             .clipped_region = {0}},
        .blur_data = &scene->blur_data,
        .blur_strength = 1.0f,
    };
    bool result = fx_render_pass_add_optimized_blur(fx_pass, &blur_options);
    if (result) {
      scene_blur->dirty = false;
    }
  }
}

// The box of the surface behind a blur's mask, relative to the output. Returns false when the surface is disabled.
static bool blur_mask_surface_box(struct wlr_scene_buffer* mask, const struct render_data* data, struct wlr_box* box) {
  const bool enabled = wlr_scene_node_coords(&mask->node, &box->x, &box->y);
  box->x -= data->logical.x;
  box->y -= data->logical.y;
  scene_node_get_size(&mask->node, &box->width, &box->height);
  return enabled;
}

void scene_blur_clip_to_drawn(
    struct wlr_scene_node* node, const struct render_data* data, int x, int y, pixman_region32_t* region
) {
  struct wlr_scene_blur* blur = wlr_scene_blur_from_node(node);
  const pixman_region32_t* blur_clip = wlr_scene_node_get_clip_region(node);
  // Surface textures sample from a pixel-aligned origin. Rasterize their local blur region against that same
  // origin; fractional presentation already applied its clip in scene_entry_render.
  // An analytic shell clip bounds the work, not the ink. Its shader owns coverage, including the far output pixel.
  // Tiled siblings divide one outline between their clips, so each physical pixel must belong to only one of them.
  const bool clips_ink = !blur->has_shell_material || blur->shell.tile_count > 0;
  if (!clips_ink || blur_clip == NULL || scene_presentation_transform(node).active) {
    return;
  }
  struct wlr_scene_buffer* mask = wlr_scene_blur_get_transparency_mask_source(blur);
  struct wlr_box logical = {0};
  const bool surface_enabled = mask != NULL && blur_mask_surface_box(mask, data, &logical);
  pixman_region32_t exact;
  pixman_region32_init(&exact);
  pixman_region32_copy(&exact, blur_clip);
  pixman_region32_translate(&exact, x, y);
  const bool surface_aligned = mask != NULL
      && (scene_blur_region_source(blur) != NULL || surface_enabled)
      && !mask->continuous_sampling
      && !scene_presentation_transform(&mask->node).active;
  logical_to_buffer_pixel_centers(
      &exact, data, surface_aligned ? &logical : NULL, surface_aligned && mask->independent_size
  );
  struct wlr_box unmasked_box = blur->unmasked_box;
  if (surface_aligned && !wlr_box_empty(&unmasked_box)) {
    // The title follows the frame's rounded edges, independently of the surface origin.
    unmasked_box.x += x;
    unmasked_box.y += y;
    transform_node_box(&unmasked_box, data, node);
    pixman_region32_union_rect(&exact, &exact, unmasked_box.x, unmasked_box.y, unmasked_box.width, unmasked_box.height);
  }
  pixman_region32_intersect(region, region, &exact);
  pixman_region32_fini(&exact);
}

void render_blur_entry(
    const struct render_list_entry* entry, const struct render_data* data, const struct wlr_box* node_box,
    pixman_region32_t* render_region
) {
  struct wlr_scene_node* node = entry->node;
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(data->render_pass);
  const int x = entry->x - data->logical.x;
  const int y = entry->y - data->logical.y;
  struct wlr_scene* scene = data->output->scene;
  struct wlr_box dst_box = *node_box;
  struct wlr_scene_blur* blur = wlr_scene_blur_from_node(node);
  struct scene_animation* backdrop = scene_backdrop_animation(data->effects, node);
  if (backdrop != NULL
      && (backdrop->shaders[FX_SLOT_WINDOW]->renderer != fx_pass->buffer->renderer
          || (data->effect_capture && !data->include_capture_effects))) {
    backdrop = NULL;
  }
  const bool live = scene_blur_node_effective(scene, blur, NULL);
  if (backdrop == NULL && !live && !blur->has_shell_material) {
    return;
  }
  // Layer arrangement rounds the output size up, while the scene's logical resolution rounds down.
  if (blur->has_shell_material
      && x == 0
      && y == 0
      && blur->width >= data->logical.width
      && blur->height >= data->logical.height
      && !scene_presentation_transform(node).active) {
    dst_box = (struct wlr_box){.width = data->logical.width, .height = data->logical.height};
    transform_output_box(&dst_box, data);
  }
  struct wlr_scene_buffer* mask = wlr_scene_blur_get_transparency_mask_source(blur);
  const struct wlr_box* client_region = scene_blur_region_source(blur);
  // A shared title extends the backdrop, but the request maps to the client alone.
  const int top = blur->unmasked_box.height;
  const struct wlr_box client = {x, y + top, blur->width, blur->height - top};
  struct wlr_box logical = client;
  if (mask != NULL && client_region != NULL) {
    blur_mask_surface_box(mask, data, &logical);
  }
  struct wlr_box unmasked_box = blur->unmasked_box;
  if (!wlr_box_empty(&unmasked_box)) {
    unmasked_box.x += x;
    unmasked_box.y += y;
    transform_node_box(&unmasked_box, data, node);
  }
  scene_blur_clip_to_drawn(node, data, x, y, render_region);
  if (pixman_region32_empty(render_region)) {
    return;
  }

  struct blur_region_sample region_sample = {0};
  if (client_region != NULL) {
    prepare_blur_region_sample(blur, data, mask, client, logical, client_region, &region_sample);
    // Keep the client inside its surface raster, even when the mask duplicates an edge texel.
    const struct wlr_box* surface = &region_sample.surface_box;
    if (mask != NULL && mask->independent_size && top == 0 && wlr_box_equal(&logical, &client)) {
      dst_box = *surface;
    }
    pixman_region32_t coverage;
    pixman_region32_init(&coverage);
    if (region_sample.texture != NULL) {
      pixman_region32_union_rect(&coverage, &coverage, surface->x, surface->y, surface->width, surface->height);
    }
    if (!wlr_box_empty(&unmasked_box)) {
      pixman_region32_union_rect(
          &coverage, &coverage, unmasked_box.x, unmasked_box.y, unmasked_box.width, unmasked_box.height
      );
    }
    pixman_region32_intersect(render_region, render_region, &coverage);
    pixman_region32_fini(&coverage);
    if (pixman_region32_empty(render_region)) {
      return;
    }
  }
  struct wlr_texture* tex = NULL;

  struct fx_corner_radii blur_corners = blur->corners;
  fx_corner_radii_transform(data->transform, &blur_corners);
  struct wlr_box blur_clip_box = blur->clipped_region.area;
  struct fx_corner_radii blur_clip_corners = blur->clipped_region.corners;
  blur_clip_box.x += x;
  blur_clip_box.y += y;
  transform_node_box(&blur_clip_box, data, node);
  fx_corner_radii_transform(data->transform, &blur_clip_corners);
  const struct clipped_fregion blur_clipped_region = {
      .area = blur_clip_box,
      .corners = fx_corner_radii_scale(blur_clip_corners, data->scale),
      .inside = blur->clipped_region.inside,
  };

  enum wl_output_transform mask_transform = WL_OUTPUT_TRANSFORM_NORMAL;
  struct wlr_fbox mask_src_box = {0};
  struct blur_mask_collector mask_col = {
      .data = data,
      .render_region = render_region,
      .ignore_alpha = blur->ignore_alpha,
  };
  pixman_region32_init(&mask_col.opaque_cover);
  // Output pixels the mask is certain to pass, which the composite draws without the stencil.
  pixman_region32_t mask_pass;
  pixman_region32_init(&mask_pass);
  if (client_region == NULL && mask != NULL && blur->ignore_alpha > 0.0F) {
    struct wlr_scene_surface* mask_surface = wlr_scene_surface_try_from_buffer(mask);
    mask_col.root_surface = mask_surface != NULL ? mask_surface->surface : NULL;
    // Surface-backed masks collect every buffer in the parent tree belonging to the same root surface (so subsurfaces
    // contribute to the stencil). Non-surface buffers (e.g. overview card mirrors) collect all sibling buffers in the
    // parent tree, since a card tree holds only that window's mirrored buffers.
    struct wlr_scene_node* walk_root = node->parent != NULL ? &node->parent->node : &mask->node;
    int root_lx = 0, root_ly = 0;
    if (wlr_scene_node_coords(walk_root, &root_lx, &root_ly)) {
      // wlr_scene_node_for_each_buffer starts at (0, 0) and adds walk_root->x/y itself, so subtract them to land
      // on scene-absolute coordinates.
      mask_col.origin_x = root_lx - walk_root->x;
      mask_col.origin_y = root_ly - walk_root->y;
      wlr_scene_node_for_each_buffer(walk_root, collect_blur_mask_buffer, &mask_col);
      for (size_t i = 0; i < mask_col.count; i++) {
        mask_col.items[i].clip_box = &mask_col.clip_boxes[i];
        mask_col.items[i].base.alpha = &mask_col.opacities[i];
      }
      if (mask_col.count > 0) {
        blur_mask_pass_region(&mask_pass, &mask_col.opaque_cover, &blur_clipped_region);
      }
    }
    if (mask_col.count == 0) {
      tex = scene_buffer_get_texture(mask, data->output->output->renderer);
      mask_transform = wlr_output_transform_invert(mask->transform);
      mask_transform = wlr_output_transform_compose(mask_transform, data->transform);
      mask_src_box = mask->src_box;
    }
  } else if (client_region == NULL && mask != NULL) {
    tex = scene_buffer_get_texture(mask, data->output->output->renderer);
    mask_transform = wlr_output_transform_invert(mask->transform);
    mask_transform = wlr_output_transform_compose(mask_transform, data->transform);
    mask_src_box = mask->src_box;
  }

  const float material_corners[4] = {
      blur->corners.top_left, blur->corners.top_right, blur->corners.bottom_right, blur->corners.bottom_left
  };
  struct fx_effect_composite backdrop_effect;
  if (backdrop != NULL) {
    backdrop_effect = (struct fx_effect_composite){
        .shader = backdrop->shaders[FX_SLOT_WINDOW],
        .parameters = &backdrop->parameters[FX_SLOT_WINDOW],
        .corner_radius = material_corners,
        .audio = data->audio,
        .box = dst_box,
        .logical_box = {.x = x, .y = y, .width = blur->width, .height = blur->height},
        .transform = data->transform,
        .capture_clip = render_region,
        .output_clip = render_region,
        .history = &backdrop->histories[FX_SLOT_WINDOW],
        .output = data->output->output,
        .update_history = !data->shadow_capture && data->backdrop_group == NULL && !workspace_repeated(node, data),
        .replace = true,
        .role = data->effect_capture ? 1 : 0,
    };
  }

  struct fx_render_blur_pass_options blur_options = {
      .shell = blur->has_shell_material ? &blur->shell : NULL,
      .shell_scale = data->scale,
      .shell_width = blur->width,
      .shell_height = blur->height,
      .shell_transform = data->transform,
      .backdrop = backdrop != NULL ? &backdrop_effect : NULL,
      .tex_options =
          {
              .base =
                  (struct wlr_render_texture_options){
                      .texture = tex,
                      .src_box = mask_src_box,
                      .dst_box = dst_box,
                      .transform = mask_transform,
                      .clip = render_region,
                      .alpha = &blur->alpha,
                      .filter_mode = WLR_SCALE_FILTER_BILINEAR,
                      .blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
                  },
              .region_mask = region_sample.texture,
              .region_mask_box = region_sample.output_box,
              .region_mask_transform = region_sample.output_transform,
              .clip_box = &dst_box,
              .corners = fx_corner_radii_scale(blur_corners, data->scale),
              .discard_transparent = false,
          },
      .mask_textures = mask_col.items,
      .mask_texture_count = mask_col.count,
      .unmasked_box = unmasked_box,
      .mask_pass_region = pixman_region32_not_empty(&mask_pass) ? &mask_pass : NULL,
      .use_optimized_blur = blur->should_only_blur_bottom_layer && !(data->capture_exclusion && data->effect_capture),
      .blur_data = &scene->blur_data,
      .ignore_alpha = client_region == NULL && mask != NULL ? blur->ignore_alpha : 0.0F,
      .blur_strength = blur->has_shell_material && !live ? 0.0f : blur->strength,
      .clipped_region = blur_clipped_region,
  };
  struct live_blur_cache_draw cache_draw;
  scene_live_blur_cache_begin_draw(data, fx_pass, blur, render_region, &blur_options, &cache_draw);
  fx_render_pass_add_blur(fx_pass, &blur_options);
  scene_live_blur_cache_end_draw(fx_pass, &cache_draw);
  pixman_region32_fini(&mask_pass);
  pixman_region32_fini(&mask_col.opaque_cover);
  free(mask_col.items);
  free(mask_col.clip_boxes);
  free(mask_col.opacities);
}
