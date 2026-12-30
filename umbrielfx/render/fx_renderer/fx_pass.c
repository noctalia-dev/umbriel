#include "render/egl.h"
#include "render/fx_renderer/animation_history.h"
#include "render/fx_renderer/fx_renderer.h"
#include "render/fx_renderer/pass/output_transform.h"
#include "render/pass.h"
#include "render/tracy.h"
#include "umbrielfx/render/fx_renderer/fx_offscreen_buffers.h"
#include "util/matrix.h"

#include <GLES2/gl2ext.h>
#include <assert.h>
#include <drm_fourcc.h>
#include <errno.h>
#include <linux/dma-buf.h>
#include <pixman.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <wlr/render/allocator.h>
#include <wlr/render/drm_syncobj.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/util/log.h>

static const struct wlr_render_pass_impl render_pass_impl;

struct fx_gles_render_pass* fx_get_render_pass(struct wlr_render_pass* render_pass) {
  assert(render_pass->impl == &render_pass_impl);
  struct fx_gles_render_pass* pass = wl_container_of(render_pass, pass, base);
  return pass;
}

// Attach the render fence to the target's DMA-BUF, as wlroots' Vulkan renderer does, and wait on it where the
// driver ignores implicit fences. False when there is no fence to order the client's read.
static bool sync_implicit_target(struct fx_renderer* renderer, struct wlr_buffer* buffer) {
  struct wlr_egl* egl = renderer->egl;
  EGLSyncKHR sync = wlr_egl_create_sync(egl, -1);
  if (sync == EGL_NO_SYNC_KHR) {
    return false;
  }
  // The native fence has no fd until flushed.
  glFlush();

  bool attached = false;
  struct wlr_dmabuf_attributes dmabuf = {0};
  int sync_file_fd = wlr_buffer_get_dmabuf(buffer, &dmabuf) ? wlr_egl_dup_fence_fd(egl, sync) : -1;
  if (sync_file_fd >= 0) {
    attached = true;
    for (int i = 0; i < dmabuf.n_planes; i++) {
      struct dma_buf_import_sync_file data = {
          .flags = DMA_BUF_SYNC_WRITE,
          .fd = sync_file_fd,
      };
      int ret;
      do {
        ret = ioctl(dmabuf.fd[i], DMA_BUF_IOCTL_IMPORT_SYNC_FILE, &data);
      } while (ret != 0 && (errno == EINTR || errno == EAGAIN));
      if (ret != 0) {
        wlr_log_errno(WLR_DEBUG, "DMA_BUF_IOCTL_IMPORT_SYNC_FILE failed");
        attached = false;
        break;
      }
    }
    close(sync_file_fd);
  }

  bool ok = attached && !egl->ignores_implicit_fences;
  if (!ok && egl->eglClientWaitSyncKHR != NULL) {
    ok = egl->eglClientWaitSyncKHR(egl->display, sync, 0, EGL_FOREVER_KHR) == EGL_CONDITION_SATISFIED_KHR;
  }
  wlr_egl_destroy_sync(egl, sync);
  return ok;
}

static bool render_pass_submit(struct wlr_render_pass* wlr_pass) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(wlr_pass);
  struct fx_renderer* renderer = pass->buffer->renderer;
  struct fx_render_timer* timer = pass->timer;
  bool ok = false;

  TRACY_ZONE_START;
  TRACY_GPU_ZONE_START(renderer);
  // The GPU zones end before the flush or fence: an end query issued after it
  // would run with the next frame's commands and stretch the zone to about one
  // refresh period.
  TRACY_FN(bool gpu_zones_open = true;)
  push_fx_debug(renderer);
  if (pass->require_animation_success && (pass->animation_failed || glGetError() != GL_NO_ERROR)) {
    goto out;
  }
  if (pass->output_buffers != NULL && pass->needs_full_damage) {
    const pixman_box32_t output_box = {
        .x1 = 0,
        .y1 = 0,
        .x2 = pass->output_buffer->buffer->width,
        .y2 = pass->output_buffer->buffer->height,
    };
    if (pixman_region32_contains_rectangle(&pass->updated_region, &output_box) != PIXMAN_REGION_IN) {
      wlr_log(WLR_ERROR, "Shared composition buffer was not fully initialized");
      goto out;
    }
  }
  if (!fx_output_transform_apply(pass)) {
    goto out;
  }

  if (timer) {
    // clear disjoint flag
    GLint64 disjoint;
    renderer->procs.glGetInteger64vEXT(GL_GPU_DISJOINT_EXT, &disjoint);
    // set up the query
    renderer->procs.glQueryCounterEXT(timer->id, GL_TIMESTAMP_EXT);
    // get end-of-CPU-work time in GL time domain
    renderer->procs.glGetInteger64vEXT(GL_TIMESTAMP_EXT, &timer->gl_cpu_end);
    // get end-of-CPU-work time in CPU time domain
    clock_gettime(CLOCK_MONOTONIC, &timer->cpu_end);
  }

  TRACY_FN(tracy_gpu_zone_end(&gpu_ctx); tracy_gpu_zone_end(&pass->frame_gpu_zone); gpu_zones_open = false;)

  // A synchronous CPU copy: the DMA-BUF holds the frame once it returns.
  if (pass->output_buffer->readback && !fx_framebuffer_write_back(pass->output_buffer)) {
    goto out;
  }

  if (pass->signal_timeline != NULL) {
    EGLSyncKHR sync = wlr_egl_create_sync(renderer->egl, -1);
    if (sync == EGL_NO_SYNC_KHR) {
      goto out;
    }

    int sync_file_fd = wlr_egl_dup_fence_fd(renderer->egl, sync);
    wlr_egl_destroy_sync(renderer->egl, sync);
    if (sync_file_fd < 0) {
      goto out;
    }

    ok = wlr_drm_syncobj_timeline_import_sync_file(pass->signal_timeline, pass->signal_point, sync_file_fd);
    close(sync_file_fd);
    if (!ok) {
      goto out;
    }
  } else if (pass->implicit_sync_target && !pass->output_buffer->readback) {
    if (!sync_implicit_target(renderer, pass->output_buffer->buffer)) {
      glFinish();
    }
  } else if (pass->output_target && renderer->nvidia_sync_workaround && renderer->egl->ignores_implicit_fences) {
    // NVIDIA cannot order this output through implicit fences. Complete rendering before presenting it.
    glFinish();
  } else {
    glFlush();
  }

  ok = !pass->capture_blocked;

out:
  fx_animation_history_commit_updates(pass, ok);
  pass->output_buffer->effect_capture_valid = ok && pass->effect_capture_saved;
  if (!pass->effect_capture_saved) {
    fx_framebuffer_release_effect_capture(pass->output_buffer);
  }
  if (pass->output_buffers != NULL && pass->offscreen_composition) {
    pass->output_buffers->sdr_composition_valid = ok;
  } else if (pass->output_buffers != NULL) {
    if (ok) {
      pass->output_buffers->blend_valid = true;
      if (pixman_region32_not_empty(&pass->updated_region)) {
        pass->output_buffers->blend_generation++;
        if (pass->output_buffers->blend_generation == 0) {
          pass->output_buffers->blend_generation++;
        }
      }
      pass->output_buffer->output_generation = pass->output_buffers->blend_generation;
    } else {
      pass->output_buffers->blend_valid = false;
      pass->output_buffer->output_generation = 0;
    }
  }
  struct fx_offscreen_buffers* fbos =
      pass->fx_offscreen_buffers != NULL ? pass->fx_offscreen_buffers : pass->output_buffers;
  if (fbos != NULL) {
    if (pass->blur_saved_pixels_buffer != NULL) {
      fx_scratch_release(fbos, pass->blur_saved_pixels_buffer);
      pass->blur_saved_pixels_buffer = NULL;
    }
    if (pass->shadow_caster_fb != NULL) {
      fx_scratch_release(fbos, pass->shadow_caster_fb);
      pass->shadow_caster_fb = NULL;
    }
    fx_scratch_end_frame(fbos, pass->defer_scratch_retirement ? UINT32_MAX : FX_SCRATCH_IDLE_FRAME_LIMIT);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);

  pop_fx_debug(renderer);
  TRACY_FN(if (gpu_zones_open) {
    tracy_gpu_zone_end(&gpu_ctx);
    tracy_gpu_zone_end(&pass->frame_gpu_zone);
  })
  TRACY_ZONE_END;
  TRACY_GPU_ZONE_COLLECT(renderer);

  wlr_egl_restore_context(&pass->prev_ctx);

  wlr_drm_syncobj_timeline_unref(pass->signal_timeline);
  wlr_buffer_unlock(pass->output_buffer->buffer);
  wlr_color_transform_unref(pass->color_transform);

  pass->fx_offscreen_buffers = NULL;
  pixman_region32_fini(&pass->blur_padding_region);
  pixman_region32_fini(&pass->updated_region);

  free(pass);

  return ok;
}

static void
render_pass_add_texture(struct wlr_render_pass* wlr_pass, const struct wlr_render_texture_options* options) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(wlr_pass);
  const struct fx_render_texture_options fx_options = fx_render_texture_options_default(options);
  // Re-use fx function but with default options
  // TODO: Simplified version?
  fx_render_pass_add_texture(pass, &fx_options);
}

static void render_pass_add_rect(struct wlr_render_pass* wlr_pass, const struct wlr_render_rect_options* options) {
  struct fx_gles_render_pass* pass = fx_get_render_pass(wlr_pass);
  const struct fx_render_rect_options fx_options = fx_render_rect_options_default(options);
  // Re-use fx function but with default options
  // TODO: Simplified version?
  fx_render_pass_add_rect(pass, &fx_options);
}

static const struct wlr_render_pass_impl render_pass_impl = {
    .submit = render_pass_submit,
    .add_texture = render_pass_add_texture,
    .add_rect = render_pass_add_rect,
};

void fx_pass_mark_updated(struct fx_gles_render_pass* pass, const struct wlr_box* box, const pixman_region32_t* clip) {
  if (pass->animation_depth > 0
      && !pass->suppress_capture_draws
      && box != NULL
      && box->width > 0
      && box->height > 0
      && (clip == NULL || pixman_region32_not_empty(clip))) {
    pass->animation_has_draws[pass->animation_depth - 1] = true;
  }
  if ((!pass->has_color_transform && !pass->offscreen_composition) || pass->suppress_updated) {
    return;
  }
  pixman_region32_t region;
  pixman_region32_init_rect(&region, box->x, box->y, box->width, box->height);
  if (clip != NULL) {
    pixman_region32_intersect(&region, &region, clip);
  }
  pixman_region32_union(&pass->updated_region, &pass->updated_region, &region);
  pixman_region32_fini(&region);
}

bool fx_render_pass_save_effect_capture(struct fx_gles_render_pass* pass) {
  struct fx_framebuffer* output = pass->output_buffer;
  struct fx_renderer* renderer = output->renderer;
  struct fx_framebuffer** capture = &output->effect_capture_buffer;
  const int width = output->buffer->width, height = output->buffer->height;
  if (*capture != NULL && (*capture)->buffer->n_locks > 0) {
    // A reader still holds the previous copy; it keeps that one.
    fx_framebuffer_release_effect_capture(output);
  }
  struct wlr_allocator* allocator =
      pass->fx_offscreen_buffers != NULL ? pass->fx_offscreen_buffers->allocator : renderer->allocator;
  bool failed = allocator == NULL || renderer->fail_effect_capture_for_test, ok = false;
  fx_framebuffer_get_or_create_custom(renderer, allocator, width, height, output->drm_format, capture, &failed);
  if (!failed && *capture != NULL) {
    (*capture)->effect_capture_parent = output;
    if (!pass->has_color_transform) {
      ok = fx_framebuffer_copy(
          *capture, pass->buffer, WLR_COLOR_TRANSFER_FUNCTION_SRGB, WLR_COLOR_TRANSFER_FUNCTION_SRGB
      );
    } else if (output->capture_sdr) {
      // The SDR view of a transformed output: its linear blend buffer,
      // encoded with the curve its SDR content was decoded with.
      ok = fx_framebuffer_copy(*capture, pass->buffer, WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR, pass->sdr_tf);
    } else {
      pass->output_buffer = *capture;
      ok = pixman_region32_not_empty(&pass->updated_region) && fx_output_transform_apply(pass);
      pass->output_buffer = output;
    }
  }
  fx_framebuffer_bind(pass->buffer);
  glViewport(0, 0, pass->buffer->buffer->width, pass->buffer->buffer->height);
  pass->effect_capture_saved = ok;
  if (!ok && !renderer->effect_capture_failure_logged) {
    renderer->effect_capture_failure_logged = true;
    wlr_log(WLR_ERROR, "Cannot save an effect capture; captures and display show frames without in-place effects");
  }
  return ok;
}

void fx_renderer_fail_effect_capture_for_test(struct wlr_renderer* renderer, bool fail) {
  fx_get_renderer(renderer)->fail_effect_capture_for_test = fail;
}

static const char* reset_status_str(GLenum status) {
  switch (status) {
  case GL_GUILTY_CONTEXT_RESET_KHR:
    return "guilty";
  case GL_INNOCENT_CONTEXT_RESET_KHR:
    return "innocent";
  case GL_UNKNOWN_CONTEXT_RESET_KHR:
    return "unknown";
  default:
    return "<invalid>";
  }
}

// Composes in linear light: resolves the output transform and points the pass at the FP16 blend buffer, shared with
// the output swapchain when `output_buffers` is set and otherwise kept with `buffer`.
static bool begin_linear_target(
    struct fx_gles_render_pass* pass, struct fx_framebuffer* buffer, struct wlr_color_transform* transform,
    struct fx_offscreen_buffers* output_buffers, enum wlr_color_transfer_function pq_sdr_transfer
) {
  struct fx_renderer* renderer = buffer->renderer;
  struct wlr_buffer* wlr_buffer = buffer->buffer;
  if (!fx_output_transform_resolve(pass, renderer, transform)) {
    return false;
  }
  // The supplied transform's EOTF stage says how the frame is written, not
  // how its content is decoded: untagged SDR is sRGB, so only a PQ
  // destination reselects the SDR decode curve (the sdr_transfer setting).
  if (pass->output_tf == WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ) {
    pass->sdr_tf = pq_sdr_transfer;
  }
  struct wlr_allocator* allocator = output_buffers != NULL ? output_buffers->allocator : renderer->allocator;
  if (allocator == NULL) {
    wlr_log(WLR_ERROR, "No allocator available for FP16 blend buffer");
    return false;
  }

  struct fx_framebuffer** blend_buffer = output_buffers != NULL ? &output_buffers->blend_buffer : &buffer->blend_buffer;
  // The shared blend buffer must hold the latest complete frame. A new or
  // resized one has no valid pixels outside partial damage (including what
  // blur samples), so the frame that creates it redraws everything.
  const bool needs_full_damage = output_buffers != NULL
      && (*blend_buffer == NULL
          || (*blend_buffer)->buffer == NULL
          || (*blend_buffer)->buffer->width != wlr_buffer->width
          || (*blend_buffer)->buffer->height != wlr_buffer->height
          || (*blend_buffer)->drm_format != DRM_FORMAT_ABGR16161616F
          || !output_buffers->blend_valid
          || output_buffers->blend_sdr_tf != pass->sdr_tf);
  bool failed = false;
  fx_framebuffer_get_or_create_custom(
      renderer, allocator, wlr_buffer->width, wlr_buffer->height, DRM_FORMAT_ABGR16161616F, blend_buffer, &failed
  );
  if (failed || *blend_buffer == NULL) {
    if (output_buffers != NULL) {
      output_buffers->blend_valid = false;
    }
    return false;
  }
  if (output_buffers != NULL) {
    if (needs_full_damage) {
      output_buffers->blend_valid = false;
      output_buffers->sdr_capture_generation = 0;
    }
    output_buffers->blend_sdr_tf = pass->sdr_tf;
    pass->needs_full_damage = needs_full_damage;
  } else {
    (*blend_buffer)->blend_parent = buffer;
  }
  pass->buffer = *blend_buffer;
  pass->has_color_transform = true;
  return true;
}

// Composes encoded SDR in the output's shared buffer, which blur can sample.
static bool begin_sdr_composition(
    struct fx_gles_render_pass* pass, struct fx_framebuffer* buffer, struct fx_offscreen_buffers* output_buffers
) {
  struct fx_renderer* renderer = buffer->renderer;
  struct wlr_buffer* wlr_buffer = buffer->buffer;
  if (output_buffers == NULL || output_buffers->allocator == NULL) {
    return false;
  }

  bool ten_bit_output = buffer->drm_format == DRM_FORMAT_XRGB2101010 || buffer->drm_format == DRM_FORMAT_XBGR2101010;
  const uint32_t format =
      ten_bit_output && renderer->wlr_renderer.features.output_color_transform && renderer->exts.half_float_linear
      ? DRM_FORMAT_ABGR16161616F
      : DRM_FORMAT_ABGR8888;
  struct fx_framebuffer** composition = &output_buffers->sdr_composition_buffer;
  pass->needs_full_damage = !output_buffers->sdr_composition_valid
      || *composition == NULL
      || (*composition)->buffer->width != wlr_buffer->width
      || (*composition)->buffer->height != wlr_buffer->height
      || (*composition)->drm_format != format;

  if (pass->needs_full_damage) {
    output_buffers->sdr_composition_valid = false;
  }

  bool failed = false;
  fx_framebuffer_get_or_create_custom(
      renderer, output_buffers->allocator, wlr_buffer->width, wlr_buffer->height, format, composition, &failed
  );
  if (failed || *composition == NULL) {
    output_buffers->sdr_composition_valid = false;
    return false;
  }

  pass->buffer = *composition;
  pass->offscreen_composition = true;
  wlr_matrix_identity(pass->output_matrix);
  pass->output_tf = WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR;
  return true;
}

struct fx_gles_render_pass* fx_begin_buffer_pass(
    struct fx_framebuffer* buffer, const struct wlr_egl_context* prev_ctx,
    const struct wlr_buffer_pass_options* options, struct fx_offscreen_buffers* output_buffers,
    enum wlr_color_transfer_function pq_sdr_transfer, bool offscreen_composition
) {
  struct fx_renderer* renderer = buffer->renderer;
  struct wlr_buffer* wlr_buffer = buffer->buffer;
  const bool has_color_transform = options->color_transform != NULL;
  buffer->capture_sdr = false;
  buffer->sdr_capture_valid = false;
  buffer->effect_capture_valid = false;
  buffer->capture_protected = false;
  buffer->capture_policy_owner = NULL;
  buffer->output_buffers = has_color_transform ? output_buffers : NULL;
  buffer->output_generation = 0;

  if (renderer->procs.glGetGraphicsResetStatusKHR) {
    GLenum status = renderer->procs.glGetGraphicsResetStatusKHR();
    if (status != GL_NO_ERROR) {
      wlr_log(WLR_ERROR, "GPU reset (%s)", reset_status_str(status));
      wl_signal_emit_mutable(&renderer->wlr_renderer.events.lost, NULL);
      return NULL;
    }
  }

  struct fx_gles_render_pass* pass = calloc(1, sizeof(*pass));
  if (pass == NULL) {
    return NULL;
  }

  pass->buffer = buffer;
  pass->sdr_tf = WLR_COLOR_TRANSFER_FUNCTION_SRGB;
  if (has_color_transform) {
    if (!begin_linear_target(pass, buffer, options->color_transform, output_buffers, pq_sdr_transfer)) {
      free(pass);
      return NULL;
    }
  } else if (offscreen_composition && !begin_sdr_composition(pass, buffer, output_buffers)) {
    free(pass);
    return NULL;
  }

  GLint fbo = fx_framebuffer_get_fbo(pass->buffer);
  if (!fbo) {
    if (pass->offscreen_composition) {
      output_buffers->sdr_composition_valid = false;
    }
    free(pass);
    return NULL;
  }

  wlr_render_pass_init(&pass->base, &render_pass_impl);
  wlr_buffer_lock(wlr_buffer);
  pass->output_buffer = buffer;
  pass->timer = options->timer != NULL ? fx_get_render_timer(options->timer) : NULL;
  pass->prev_ctx = *prev_ctx;
  buffer->sdr_capture_tf = pass->sdr_tf;
  pass->color_transform = has_color_transform ? wlr_color_transform_ref(options->color_transform) : NULL;
  pass->output_buffers = output_buffers;
  if (options->signal_timeline != NULL) {
    pass->signal_timeline = wlr_drm_syncobj_timeline_ref(options->signal_timeline);
    pass->signal_point = options->signal_point;
  }

  pass->fx_offscreen_buffers = NULL;
  pixman_region32_init(&pass->blur_padding_region);
  pixman_region32_init(&pass->updated_region);
  pass->has_blur = false;
  wl_list_init(&pass->animation_history_updates);

  matrix_projection(pass->projection_matrix, wlr_buffer->width, wlr_buffer->height, WL_OUTPUT_TRANSFORM_FLIPPED_180);

  push_fx_debug(renderer);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);

  glViewport(0, 0, wlr_buffer->width, wlr_buffer->height);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glDisable(GL_SCISSOR_TEST);

  pop_fx_debug(renderer);
  return pass;
}
