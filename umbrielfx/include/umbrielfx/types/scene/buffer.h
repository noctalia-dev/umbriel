#ifndef UMBRIELFX_TYPES_SCENE_BUFFER_H
#define UMBRIELFX_TYPES_SCENE_BUFFER_H

#include "umbrielfx/types/fx/clipped_region.h"
#include "umbrielfx/types/wlr_scene.h"

/** Preserve continuous texture coordinates while fractional presentation bounds animate. */
void wlr_scene_buffer_set_continuous_sampling(struct wlr_scene_buffer* scene_buffer, bool enabled);

/**
 * Match the desktop's near-1:1 source adjustment without following animated raster
 * sizes. Reference dimensions are physical pixels in source-buffer axes. Zero
 * clears the reference and keeps the original source extent.
 */
void wlr_scene_buffer_set_sampling_reference_size(struct wlr_scene_buffer* scene_buffer, int width, int height);

/** Crop the sampled source in normalized buffer axes without snapping the crop to texels. NULL clears it. */
void wlr_scene_buffer_set_sampling_source_crop(struct wlr_scene_buffer* scene_buffer, const struct wlr_fbox* crop);

/**
 * Sets the corner radius of all corners to round of this buffer
 */
void wlr_scene_buffer_set_corner_radius(struct wlr_scene_buffer* scene_buffer, int radii);

/**
 * Sets the corner radii of this buffer
 */
void wlr_scene_buffer_set_corner_radii(struct wlr_scene_buffer* scene_buffer, struct fx_corner_radii corner_radii);

/**
 * Sets the box the corner radii of this buffer describe, in node-relative
 * coordinates. NULL or an empty box rounds the buffer's own destination box.
 */
void wlr_scene_buffer_set_corner_box(struct wlr_scene_buffer* scene_buffer, const struct wlr_box* box);

/**
 * Decode a source whose curve is exactly a power when no named transfer
 * function states it. Zero clears it; a curve with neither a name nor a power
 * decodes through wlr_scene_buffer_set_decode_transform instead.
 */
void wlr_scene_buffer_set_transfer_function_power(struct wlr_scene_buffer* scene_buffer, float power);

/**
 * Decode a source through a 3x1D LUT transform, for a curve that is neither
 * named nor a power. The buffer holds a reference; NULL releases it.
 */
void wlr_scene_buffer_set_decode_transform(
    struct wlr_scene_buffer* scene_buffer, struct wlr_color_transform* transform
);

void wlr_scene_buffer_set_luminance_multiplier(struct wlr_scene_buffer* scene_buffer, float multiplier);

/** NULL removes custom coordinates and restores the buffer's named primaries. */
void wlr_scene_buffer_set_custom_primaries(
    struct wlr_scene_buffer* scene_buffer, const struct wlr_color_primaries* primaries
);

/** NULL or a zero reference restores transfer-function luminance defaults. */
void wlr_scene_buffer_set_luminances(
    struct wlr_scene_buffer* scene_buffer, const struct wlr_color_luminances* luminances, bool absolute
);

/** Copy color metadata, including optional coordinates, luminances and YUV state. */
void wlr_scene_buffer_copy_color(struct wlr_scene_buffer* dst, const struct wlr_scene_buffer* src);

#endif
