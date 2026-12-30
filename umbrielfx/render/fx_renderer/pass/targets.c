#include "render/fx_renderer/pass/targets.h"

#include "render/fx_renderer/fx_renderer.h"
#include "umbrielfx/render/fx_renderer/fx_offscreen_buffers.h"
#include "umbrielfx/render/pass.h"

#include <drm_fourcc.h>
#include <wlr/render/dmabuf.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_output.h>
#include <wlr/util/log.h>

bool fx_render_pass_init_offscreen_buffers(struct wlr_render_pass* render_pass, struct wlr_output* output) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(render_pass);
  if (output == NULL) {
    pass->fx_offscreen_buffers = NULL;
    return false;
  }
  if (pass->fx_offscreen_buffers != NULL) {
    wlr_log(WLR_ERROR, "Extra buffers called twice. Ignoring...");
    return true;
  }

  // For per output framebuffers
  pass->fx_offscreen_buffers = fx_offscreen_buffers_try_get(output);
  if (pass->fx_offscreen_buffers == NULL) {
    wlr_log(WLR_ERROR, "Failed to get/create effect framebuffers for output: %s", output->name);
    return false;
  }
  pass->fx_offscreen_buffers->allocator = output->allocator;
  return true;
}

uint32_t fx_effect_buffer_format(struct fx_renderer* renderer, uint32_t output_format, bool linear, bool alpha) {
  const bool ten_bit_output = output_format == DRM_FORMAT_XRGB2101010 || output_format == DRM_FORMAT_XBGR2101010;

  const bool fp16_renderable = renderer->wlr_renderer.features.output_color_transform;
  const bool sdr10_fp16 = ten_bit_output && fp16_renderable && renderer->exts.half_float_linear;

  const bool use_fp16 = linear || sdr10_fp16;
  if (use_fp16) {
    return DRM_FORMAT_ABGR16161616F;
  }

  return alpha ? DRM_FORMAT_ABGR8888 : DRM_FORMAT_XBGR8888;
}

uint32_t fx_pass_offscreen_format(const struct fx_gles_render_pass* pass, bool alpha) {
  return fx_effect_buffer_format(
      pass->buffer->renderer, pass->output_buffer != NULL ? pass->output_buffer->drm_format : DRM_FORMAT_INVALID,
      pass->has_color_transform, alpha
  );
}

bool fx_renderer_sdr_direct_matches_composition(struct wlr_buffer* buffer) {
  struct wlr_dmabuf_attributes dmabuf;
  if (!wlr_buffer_get_dmabuf(buffer, &dmabuf)) {
    return false;
  }
  switch (dmabuf.format) {
  case DRM_FORMAT_XRGB8888:
  case DRM_FORMAT_ARGB8888:
  case DRM_FORMAT_XBGR8888:
  case DRM_FORMAT_ABGR8888:
  case DRM_FORMAT_RGBX8888:
  case DRM_FORMAT_RGBA8888:
  case DRM_FORMAT_BGRX8888:
  case DRM_FORMAT_BGRA8888:
    return true;
  default:
    return false;
  }
}

void fx_pass_output_size(const struct fx_gles_render_pass* pass, int* out_w, int* out_h) {
  const struct fx_framebuffer* target = pass->output_buffer != NULL ? pass->output_buffer : pass->buffer;
  *out_w = target->buffer->width;
  *out_h = target->buffer->height;
}

struct fx_framebuffer* fx_pass_acquire_scratch(struct fx_gles_render_pass* pass, bool alpha, int width, int height) {
  struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  if (fbos == NULL) {
    pass->animation_failed = true;
    return NULL;
  }
  const uint32_t format = fx_pass_offscreen_format(pass, alpha);
  struct fx_framebuffer* fb = fx_scratch_acquire(fbos, width, height, format);
  fx_framebuffer_bind(pass->buffer);
  if (fb == NULL) {
    pass->animation_failed = true;
    wlr_log(WLR_ERROR, "Failed to acquire scratch framebuffer");
    return NULL;
  }
  return fb;
}

struct fx_framebuffer* fx_pass_ensure_buffer(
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

struct fx_framebuffer* fx_render_pass_blur_saved_pixels_buffer(struct fx_gles_render_pass* pass) {
  if (pass->fx_offscreen_buffers == NULL) {
    return NULL;
  }
  if (pass->blur_saved_pixels_buffer == NULL) {
    pass->blur_saved_pixels_buffer =
        fx_pass_acquire_scratch(pass, false, pass->buffer->buffer->width, pass->buffer->buffer->height);
  }
  return pass->blur_saved_pixels_buffer;
}
