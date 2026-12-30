#include "types/scene/render_content.h"

#include "render/color.h"
#include "render/fx_renderer/effect.h"
#include "types/fx/clipped_region.h"
#include "types/scene/effects.h"
#include "types/scene/presentation.h"
#include "types/wlr_scene.h"

#include <wlr/render/color.h>
#include <wlr/util/transform.h>

void render_rect_entry(
    const struct render_list_entry* entry, const struct render_data* data, const struct wlr_box* dst_box,
    const pixman_region32_t* render_region
) {
  struct fx_gles_render_pass* fx_pass = fx_get_render_pass(data->render_pass);
  const struct scene_light* light =
      data->effects != NULL && data->effects->light_layer != NULL ? scene_light_from_node(entry->node) : NULL;
  if (light != NULL) {
    if (light->source != NULL && light->source->shaders[FX_SLOT_BORDER_EFFECT] != NULL) {
      fx_render_pass_add_effect_light(
          fx_pass, data->capture_exclusion && data->effect_capture ? light->capture_cache : light->cache,
          &light->source->parameters[FX_SLOT_BORDER_EFFECT].light, dst_box, render_region
      );
    }
    return;
  }
  const int x = entry->x - data->logical.x;
  const int y = entry->y - data->logical.y;
  struct wlr_scene_rect* scene_rect = wlr_scene_rect_from_node(entry->node);
  struct fx_corner_radii rect_corners = scene_rect->corners;

  fx_corner_radii_transform(data->transform, &rect_corners);

  struct wlr_box rect_clipped_region_box = scene_rect->clipped_region.area;
  struct fx_corner_radii rect_clipped_corners = scene_rect->clipped_region.corners;

  // Node relative -> Root relative
  rect_clipped_region_box.x += x;
  rect_clipped_region_box.y += y;

  transform_node_box(&rect_clipped_region_box, data, entry->node);
  fx_corner_radii_transform(data->transform, &rect_clipped_corners);

  struct fx_render_rect_options rect_options = {
      .base =
          {
              .box = *dst_box,
              .color =
                  {
                      .r = scene_rect->color[0],
                      .g = scene_rect->color[1],
                      .b = scene_rect->color[2],
                      .a = scene_rect->color[3],
                  },
              .clip = render_region,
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
}

void scene_buffer_draw_init(
    struct scene_buffer_draw* draw, const struct render_list_entry* entry, const struct render_data* data,
    const struct wlr_box* node_box
) {
  struct wlr_scene_buffer* scene_buffer = wlr_scene_buffer_from_node(entry->node);
  const struct scene_presentation presentation = scene_presentation_transform(entry->node);
  struct fx_corner_radii buffer_corners = scene_buffer->corners;
  const int x = entry->x - data->logical.x;
  const int y = entry->y - data->logical.y;
  struct wlr_box logical_box = {.x = x, .y = y};
  scene_node_get_size(entry->node, &logical_box.width, &logical_box.height);
  struct wlr_box dst_box = *node_box;
  enum wl_output_transform transform = wlr_output_transform_invert(scene_buffer->transform);
  transform = wlr_output_transform_compose(transform, data->transform);

  // A corner box lives in scene coordinates, so its radii follow the
  // output transform alone. Radii on the buffer's own quad follow the
  // buffer transform too.
  const bool continuous = scene_buffer->continuous_sampling;
  struct wlr_fbox sampling_box = {0};
  struct wlr_fbox sampling_clip_box = {0};
  draw->corner_box = scene_buffer->corner_box;
  const bool has_corner_box = !wlr_box_empty(&draw->corner_box);
  if (continuous) {
    sampling_box = node_sampling_box(&logical_box, data, &presentation);
    if (has_corner_box || !fx_corner_radii_is_empty(&buffer_corners)) {
      dst_box = presentation_bounds(&sampling_box, true);
    }
  }
  if (has_corner_box) {
    // Node relative -> Root relative
    draw->corner_box.x += x;
    draw->corner_box.y += y;
    if (continuous) {
      sampling_clip_box = node_sampling_box(&draw->corner_box, data, &presentation);
    }
    transform_node_box(&draw->corner_box, data, entry->node);
    fx_corner_radii_transform(data->transform, &buffer_corners);
  } else {
    if (continuous && !fx_corner_radii_is_empty(&buffer_corners)) {
      sampling_clip_box = sampling_box;
    }
    fx_corner_radii_transform(transform, &buffer_corners);
  }

  // Scene buffers use zero for unset colorimetry. Resolve that implicit
  // sRGB state before calling the strict named-primaries converter.
  enum wlr_color_named_primaries named_primaries = scene_buffer->primaries;
  if (named_primaries == 0) {
    named_primaries = WLR_COLOR_NAMED_PRIMARIES_SRGB;
  }
  if (scene_buffer->has_custom_primaries) {
    draw->primaries = scene_buffer->custom_primaries;
  } else {
    wlr_color_primaries_from_named(&draw->primaries, named_primaries);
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
  draw->luminance_multiplier = scene_buffer->luminances.reference > 0.0f
      ? (src_lum.max - src_lum.min) / (src_lum.reference - src_lum.min)
      : get_luminance_multiplier(&src_lum, &srgb_lum);
  draw->luminance_multiplier *= scene_buffer->luminance_multiplier;
  // Absolute content (Windows-scRGB) keeps 1.0 at 80 cd/m² whatever
  // sdr_white is, so undo the output's reference white.
  if (scene_buffer->absolute_luminance && data->hdr && data->output->sdr_white_level > 0.0f) {
    struct wlr_color_luminances pq_lum;
    wlr_color_transfer_function_get_default_luminance(WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ, &pq_lum);
    draw->luminance_multiplier *= pq_lum.reference / data->output->sdr_white_level;
  }

  struct wlr_fbox src_box, sample_box;
  scene_buffer_sampling_source(scene_buffer, dst_box, transform, &src_box, &sample_box);
  const struct wlr_fbox crop = scene_buffer->sampling_source_crop;
  if (!wlr_fbox_empty(&crop)) {
    // Keep the base texture's texel alignment and sampling bounds, not those of the moving crop.
    src_box.x += crop.x * src_box.width;
    src_box.y += crop.y * src_box.height;
    src_box.width *= crop.width;
    src_box.height *= crop.height;
  }

  draw->options = (struct fx_render_texture_options){
      .base =
          (struct wlr_render_texture_options){
              .src_box = src_box,
              .dst_box = dst_box,
              .transform = transform,
              .alpha = &scene_buffer->opacity,
              .filter_mode = scene_buffer->filter_mode,
              .transfer_function = scene_buffer->transfer_function,
              .primaries = &draw->primaries,
              .color_encoding = scene_buffer->color_encoding,
              .color_range = scene_buffer->color_range,
              .luminance_multiplier = &draw->luminance_multiplier,
              .wait_timeline = scene_buffer->wait_timeline,
              .wait_point = scene_buffer->wait_point,
          },
      .clip_box = has_corner_box ? &draw->corner_box : &draw->options.base.dst_box,
      .corners = fx_corner_radii_scale(buffer_corners, data->scale),
      .clipped_region = {0},
      .sample_box = sample_box,
      .sampling_box = sampling_box,
      .sampling_clip_box = sampling_clip_box,
      .luminances = scene_buffer->luminances.reference > 0.0f ? &scene_buffer->luminances : NULL,
      .map_hdr_to_sdr = !data->hdr
          && (source_tf == WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ
              || scene_buffer->absolute_luminance
              || src_lum.max > src_lum.reference),
      .transfer_function_power = scene_buffer->transfer_function_power,
      .decode_transform = scene_buffer->decode_transform,
  };
}
