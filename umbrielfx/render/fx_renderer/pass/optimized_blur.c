#include "render/fx_renderer/pass/optimized_blur.h"

#include "render/fx_renderer/fx_renderer.h"
#include "render/fx_renderer/pass/blur.h"
#include "render/fx_renderer/pass/capture.h"
#include "render/fx_renderer/pass/color.h"
#include "render/fx_renderer/pass/targets.h"
#include "render/tracy.h"
#include "umbrielfx/render/fx_renderer/fx_offscreen_buffers.h"
#include "umbrielfx/render/pass.h"
#include "umbrielfx/types/fx/blur_data.h"

#include <wlr/render/dmabuf.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/util/log.h>
#include <wlr/util/region.h>

bool fx_renderer_optimized_blur_ready(struct wlr_output* output, struct wlr_buffer* buffer, bool needs_no_blur) {
  const struct fx_offscreen_buffers* fbos = fx_offscreen_buffers_lookup(output);
  struct wlr_dmabuf_attributes dmabuf;
  if (fbos == NULL
      || !wlr_buffer_get_dmabuf(buffer, &dmabuf)
      || !fbos->optimized_blur_valid
      || fbos->optimized_blur_sdr_tf != 0) {
    return false;
  }
  const uint32_t format = fx_effect_buffer_format(fbos->renderer, dmabuf.format, false, false);
  const int half_w = fx_blur_level_dim(buffer->width, 2);
  const int half_h = fx_blur_level_dim(buffer->height, 2);
  const struct fx_framebuffer* blurred = fbos->optimized_blur_buffer;
  if (blurred == NULL
      || fbos->optimized_blur_source_width != buffer->width
      || fbos->optimized_blur_source_height != buffer->height
      || blurred->buffer->width != half_w
      || blurred->buffer->height != half_h
      || blurred->drm_format != format) {
    return false;
  }
  if (needs_no_blur) {
    const struct fx_framebuffer* unblurred = fbos->optimized_no_blur_buffer;
    if (unblurred == NULL
        || unblurred->buffer->width != buffer->width
        || unblurred->buffer->height != buffer->height
        || unblurred->drm_format != format) {
      return false;
    }
  }
  return true;
}

// Allocates or reuses *slot at the requested size. Restores the pass target;
// returns NULL on allocation failure.
static struct fx_framebuffer* ensure_offscreen_buffer_size(
    struct fx_gles_render_pass* pass, struct fx_framebuffer** slot, bool alpha, int width, int height
) {
  struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  if (fbos == NULL) {
    pass->animation_failed = true;
    return NULL;
  }
  const uint32_t format = fx_pass_offscreen_format(pass, alpha);
  bool failed = false;
  fx_framebuffer_get_or_create_custom(pass->buffer->renderer, fbos->allocator, width, height, format, slot, &failed);
  fx_framebuffer_bind(pass->buffer);
  if (failed) {
    pass->animation_failed = true;
    wlr_log(WLR_ERROR, "Failed to create effect framebuffer");
    return NULL;
  }
  return *slot;
}

static struct fx_framebuffer*
ensure_offscreen_buffer(struct fx_gles_render_pass* pass, struct fx_framebuffer** slot, bool alpha) {
  return ensure_offscreen_buffer_size(pass, slot, alpha, pass->buffer->buffer->width, pass->buffer->buffer->height);
}

static bool offscreen_buffer_matches(
    const struct fx_gles_render_pass* pass, const struct fx_framebuffer* buffer, int width, int height
) {
  return buffer != NULL
      && buffer->buffer->width == width
      && buffer->buffer->height == height
      && buffer->drm_format == fx_pass_offscreen_format(pass, false);
}

static bool optimized_blur_offset(const struct fx_gles_render_pass* pass, int* out_x, int* out_y) {
  if (pass->group_depth != 0 || pass->isolation_depth != 0) {
    return false;
  }
  int ox = 0;
  int oy = 0;
  for (unsigned i = 0; i < pass->animation_depth; i++) {
    ox += pass->animation_boxes[i].x;
    oy += pass->animation_boxes[i].y;
  }
  int out_w, out_h;
  fx_pass_output_size(pass, &out_w, &out_h);
  if (pass->animation_depth == 0 && (pass->buffer->buffer->width != out_w || pass->buffer->buffer->height != out_h)) {
    return false;
  }
  *out_x = ox;
  *out_y = oy;
  return true;
}

static bool optimized_blur_aligned(const struct fx_gles_render_pass* pass) {
  int ox, oy;
  if (!optimized_blur_offset(pass, &ox, &oy) || ox != 0 || oy != 0) {
    return false;
  }
  int out_w, out_h;
  fx_pass_output_size(pass, &out_w, &out_h);
  return pass->buffer->buffer->width == out_w && pass->buffer->buffer->height == out_h;
}

static bool optimized_buffers_fit(const struct fx_gles_render_pass* pass, const struct fx_offscreen_buffers* fbos) {
  int width, height;
  fx_pass_output_size(pass, &width, &height);
  return offscreen_buffer_matches(
             pass, fbos->optimized_blur_buffer, fx_blur_level_dim(width, 2), fx_blur_level_dim(height, 2)
         )
      && fbos->optimized_blur_source_width == width
      && fbos->optimized_blur_source_height == height;
}

bool fx_render_pass_has_usable_optimized_blur(
    const struct fx_gles_render_pass* pass, const struct fx_offscreen_buffers* fbos
) {
  return optimized_blur_aligned(pass)
      && fbos != NULL
      && fbos->optimized_blur_buffer != NULL
      && fbos->optimized_blur_valid
      && fbos->optimized_blur_sdr_tf == fx_pass_linear_sdr_tf(pass)
      && optimized_buffers_fit(pass, fbos);
}

bool fx_optimized_blur_sampleable(const struct fx_gles_render_pass* pass, bool reblur, int* out_x, int* out_y) {
  *out_x = 0;
  *out_y = 0;
  if (reblur ? !optimized_blur_aligned(pass) : !optimized_blur_offset(pass, out_x, out_y)) {
    return false;
  }
  // The optimized buffers only hold content once an optimized blur node has
  // rendered on this output at the current size. Without that, blur the live
  // pass target rather than an empty buffer.
  const struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  int width, height;
  fx_pass_output_size(pass, &width, &height);
  return fbos->optimized_blur_valid
      && fbos->optimized_blur_sdr_tf == fx_pass_linear_sdr_tf(pass)
      && optimized_buffers_fit(pass, fbos)
      && (!reblur || offscreen_buffer_matches(pass, fbos->optimized_no_blur_buffer, width, height));
}

bool fx_render_pass_add_optimized_blur(
    struct fx_gles_render_pass* pass, struct fx_render_blur_pass_options* fx_options
) {
  if (!optimized_blur_aligned(pass)) {
    return false;
  }
  if (pass->fx_offscreen_buffers == NULL) {
    wlr_log(WLR_ERROR, "FX Pass offscreen buffers not initialized. Skipping optimized blur...");
    return false;
  }
  struct fx_renderer* renderer = pass->buffer->renderer;
  struct wlr_box dst_box = fx_options->tex_options.base.dst_box;

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f(
      "dst_box (WxH, X, Y): %dx%d, %d, %d", fx_options->tex_options.base.dst_box.width,
      fx_options->tex_options.base.dst_box.height, fx_options->tex_options.base.dst_box.x,
      fx_options->tex_options.base.dst_box.y
  );
  TRACY_ZONE_TEXT_f(
      "clip_box (WxH, X, Y): %dx%d, %d, %d", fx_options->tex_options.clip_box->width,
      fx_options->tex_options.clip_box->height, fx_options->tex_options.clip_box->x, fx_options->tex_options.clip_box->y
  );
  TRACY_ZONE_TEXT_f(
      "src_box (WxH, X, Y): %lfx%lf, %lf, %lf", fx_options->tex_options.base.src_box.width,
      fx_options->tex_options.base.src_box.height, fx_options->tex_options.base.src_box.x,
      fx_options->tex_options.base.src_box.y
  );
  TRACY_ZONE_TEXT_f("Ignore Alpha: %f", fx_options->ignore_alpha);
  TRACY_ZONE_TEXT_f("Discard Transparent: %f", fx_options->tex_options.discard_transparent);
  TRACY_ZONE_TEXT_f("Use Optimized Blur: %d", fx_options->use_optimized_blur);
  TRACY_ZONE_TEXT_f("Blur Options:");
  TRACY_ZONE_TEXT_f("\tNum Blur Passes: %d", fx_options->blur_data->num_passes);
  TRACY_ZONE_TEXT_f("\tBlur Radius: %f", fx_options->blur_data->radius);
  TRACY_ZONE_TEXT_f("\tBrightness: %f", fx_options->blur_data->brightness);
  TRACY_ZONE_TEXT_f("\tContrast: %f", fx_options->blur_data->contrast);
  TRACY_ZONE_TEXT_f("\tNoise: %f", fx_options->blur_data->noise);
  TRACY_ZONE_TEXT_f("\tSaturation: %f", fx_options->blur_data->saturation);
  push_fx_debug(renderer);

  pixman_region32_t clip;
  pixman_region32_init_rect(&clip, dst_box.x, dst_box.y, dst_box.width, dst_box.height);

  // Render the half-resolution blur into optimized_blur_buffer so consumers
  // fuse the final upsample without storing a full-resolution copy.
  struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  const int half_w = fx_blur_level_dim(pass->buffer->buffer->width, 2);
  const int half_h = fx_blur_level_dim(pass->buffer->buffer->height, 2);
  if (!optimized_buffers_fit(pass, fbos)) {
    fbos->optimized_blur_valid = false;
  }
  struct fx_framebuffer* blur_buffer =
      ensure_offscreen_buffer_size(pass, &fbos->optimized_blur_buffer, false, half_w, half_h);
  if (blur_buffer != NULL) {
    fbos->optimized_blur_source_width = pass->buffer->buffer->width;
    fbos->optimized_blur_source_height = pass->buffer->buffer->height;
  }
  if (pass->skip_optimized_no_blur && fbos->optimized_no_blur_buffer != NULL) {
    if (fbos->optimized_no_blur_buffer->buffer != NULL) {
      wlr_buffer_drop(fbos->optimized_no_blur_buffer->buffer);
    } else {
      fx_framebuffer_destroy(fbos->optimized_no_blur_buffer);
    }
    fbos->optimized_no_blur_buffer = NULL;
  }
  struct fx_framebuffer* no_blur_buffer =
      pass->skip_optimized_no_blur ? NULL : ensure_offscreen_buffer(pass, &fbos->optimized_no_blur_buffer, false);
  struct fx_framebuffer* fx_buffer = NULL;
  struct fx_render_blur_pass_options blur_options = *fx_options;
  blur_options.tex_options.base.clip = &clip;
  bool backdrop_leased = false;
  struct fx_framebuffer* backdrop =
      fx_pass_compose_backdrop(pass, &blur_options, blur_data_calc_size(fx_options->blur_data), &backdrop_leased);
  if (blur_buffer != NULL && (pass->skip_optimized_no_blur || no_blur_buffer != NULL)) {
    blur_options.current_buffer = backdrop;
    fx_buffer = fx_blur_buffer(pass, &blur_options, true, NULL);
  }
  bool rendered = false;
  if (fx_buffer != NULL) {
    // Include the Down/Up-sample kernel halo around dst_box so fused/split
    // consumers and partial-strength re-blurs near dst_box edges have valid neighbors.
    struct blur_data effective_blur = blur_data_apply_strength(fx_options->blur_data, fx_options->blur_strength);
    pixman_region32_t expanded_clip;
    fx_blur_damage_region(
        &expanded_clip, &clip, NULL, blur_data_calc_size(&effective_blur), pass->buffer->buffer->width,
        pass->buffer->buffer->height
    );

    pixman_region32_t half_clip;
    pixman_region32_init(&half_clip);
    wlr_region_scale(&half_clip, &expanded_clip, 0.5F);
    rendered = fx_render_pass_read_to_buffer(pass, &half_clip, blur_buffer, fx_buffer);
    pixman_region32_fini(&half_clip);

    if (!pass->skip_optimized_no_blur) {
      rendered = fx_render_pass_read_to_buffer(pass, &expanded_clip, no_blur_buffer, backdrop) && rendered;
    }
    pixman_region32_fini(&expanded_clip);
    fx_scratch_release(fbos, fx_buffer);
    fbos->optimized_blur_valid = rendered;
    fbos->optimized_blur_sdr_tf = fx_pass_linear_sdr_tf(pass);
  }
  if (backdrop_leased) {
    fx_scratch_release(fbos, backdrop);
  }

  pixman_region32_fini(&clip);

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
  return rendered;
}
