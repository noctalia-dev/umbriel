/*
        The original wlr_renderer was heavily referenced in making this project
        https://gitlab.freedesktop.org/wlroots/wlroots/-/tree/master/render/gles2
*/

#include "render/fx_renderer/fx_renderer.h"

#include "render/egl.h"
#include "render/fx_renderer/shaders.h"
#include "render/fx_renderer/util.h"
#include "render/pass.h"
#include "render/tracy.h"
#include "umbrielfx/render/fx_renderer/fx_offscreen_buffers.h"
#include "umbrielfx/render/fx_renderer/fx_renderer.h"
#include "umbrielfx/render/pass.h"
#include "util/time.h"

#include <GLES2/gl2.h>
#include <assert.h>
#include <drm_fourcc.h>
#include <stdio.h>
#include <stdlib.h>
#include <umbrielfx/render/effect.h>
#include <unistd.h>
#include <wlr/backend.h>
#include <wlr/render/allocator.h>
#include <wlr/render/egl.h>
#include <wlr/render/interface.h>
#include <wlr/types/wlr_output.h>
#include <wlr/util/box.h>
#include <wlr/util/log.h>
#include <xf86drm.h>

static const struct wlr_renderer_impl renderer_impl;
static const struct wlr_render_timer_impl render_timer_impl;

bool wlr_renderer_is_fx(struct wlr_renderer* wlr_renderer) { return wlr_renderer->impl == &renderer_impl; }

struct fx_renderer* fx_get_renderer(struct wlr_renderer* wlr_renderer) {
  assert(wlr_renderer_is_fx(wlr_renderer));
  struct fx_renderer* renderer = wl_container_of(wlr_renderer, renderer, wlr_renderer);
  return renderer;
}

void fx_renderer_set_allocator(struct wlr_renderer* wlr_renderer, struct wlr_allocator* allocator) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  renderer->allocator = allocator;
}

bool wlr_render_timer_is_fx(struct wlr_render_timer* timer) { return timer->impl == &render_timer_impl; }

struct fx_render_timer* fx_get_render_timer(struct wlr_render_timer* wlr_timer) {
  assert(wlr_render_timer_is_fx(wlr_timer));
  struct fx_render_timer* timer = wl_container_of(wlr_timer, timer, base);
  return timer;
}

static const struct wlr_drm_format_set*
fx_get_texture_formats(struct wlr_renderer* wlr_renderer, uint32_t buffer_caps) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  if (buffer_caps & WLR_BUFFER_CAP_DMABUF) {
    return wlr_egl_get_dmabuf_texture_formats(renderer->egl);
  } else if (buffer_caps & WLR_BUFFER_CAP_DATA_PTR) {
    return &renderer->shm_texture_formats;
  } else {
    return NULL;
  }
}

static const struct wlr_drm_format_set* fx_get_render_formats(struct wlr_renderer* wlr_renderer) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  return &renderer->render_formats;
}

// Cursor planes take ARGB8888 with the LINEAR modifier only on some drivers,
// and NVIDIA's EGL can sample that layout but not render to it. Passes on such
// buffers render into a renderbuffer and fx_framebuffer_write_back copies the
// pixels into the mapped DMA-BUF. Primary swapchains never use ARGB8888.
static void init_render_formats(struct fx_renderer* renderer) {
  const struct wlr_drm_format_set* egl_render = wlr_egl_get_dmabuf_render_formats(renderer->egl);
  const struct wlr_drm_format_set* egl_texture = wlr_egl_get_dmabuf_texture_formats(renderer->egl);

  const bool can_read_back =
      renderer->exts.EXT_read_format_bgra && (renderer->is_gles3 || renderer->exts.OES_rgb8_rgba8);
  if (can_read_back
      && wlr_drm_format_set_has(egl_texture, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR)
      && !wlr_drm_format_set_has(egl_render, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR)) {
    wlr_drm_format_set_add(&renderer->readback_formats, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR);
    wlr_log(WLR_INFO, "Rendering ARGB8888 LINEAR buffers through readback");
  }

  wlr_drm_format_set_union(&renderer->render_formats, egl_render, &renderer->readback_formats);
}

static int fx_get_drm_fd(struct wlr_renderer* wlr_renderer) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);

  if (renderer->drm_fd < 0) {
    renderer->drm_fd = wlr_egl_dup_drm_fd(renderer->egl);
  }

  return renderer->drm_fd;
}

static inline void free_shaders(struct fx_renderer* renderer) {
  push_fx_debug(renderer);
  glDeleteProgram(renderer->shaders.quad.program);
  glDeleteProgram(renderer->shaders.quad_clip.program);
  glDeleteProgram(renderer->shaders.quad_round.program);
  glDeleteProgram(renderer->shaders.border.program);
  glDeleteProgram(renderer->shaders.quad_grad.program);
  glDeleteProgram(renderer->shaders.quad_grad_round.program);
  glDeleteProgram(renderer->shaders.tex_rgba.program);
  glDeleteProgram(renderer->shaders.tex_rgbx.program);
  glDeleteProgram(renderer->shaders.tex_ext.program);
  glDeleteProgram(renderer->shaders.tex_effects_rgba.program);
  glDeleteProgram(renderer->shaders.tex_effects_rgbx.program);
  glDeleteProgram(renderer->shaders.tex_effects_ext.program);
  glDeleteProgram(renderer->shaders.tex_clamp_rgba.program);
  glDeleteProgram(renderer->shaders.tex_clamp_rgbx.program);
  glDeleteProgram(renderer->shaders.tex_clamp_ext.program);
  glDeleteProgram(renderer->shaders.tex_clamp_effects_rgba.program);
  glDeleteProgram(renderer->shaders.tex_clamp_effects_rgbx.program);
  glDeleteProgram(renderer->shaders.tex_clamp_effects_ext.program);
  glDeleteProgram(renderer->shaders.tex_box_rgba.program);
  glDeleteProgram(renderer->shaders.tex_box_rgbx.program);
  glDeleteProgram(renderer->shaders.tex_box_ext.program);
  glDeleteProgram(renderer->shaders.tex_box_effects_rgba.program);
  glDeleteProgram(renderer->shaders.tex_box_effects_rgbx.program);
  glDeleteProgram(renderer->shaders.tex_box_effects_ext.program);
  glDeleteProgram(renderer->shaders.tex_box_clamp_rgba.program);
  glDeleteProgram(renderer->shaders.tex_box_clamp_rgbx.program);
  glDeleteProgram(renderer->shaders.tex_box_clamp_ext.program);
  glDeleteProgram(renderer->shaders.tex_box_clamp_effects_rgba.program);
  glDeleteProgram(renderer->shaders.tex_box_clamp_effects_rgbx.program);
  glDeleteProgram(renderer->shaders.tex_box_clamp_effects_ext.program);
  glDeleteProgram(renderer->shaders.output.program);
  glDeleteProgram(renderer->shaders.box_shadow.program);
  glDeleteProgram(renderer->shaders.blur1.program);
  glDeleteProgram(renderer->shaders.blur2.program);
  glDeleteProgram(renderer->shaders.blur2_with_effects.base.program);
  glDeleteProgram(renderer->shaders.blur2_composite.blur.base.program);
  glDeleteProgram(renderer->shaders.blur2_composite_corners.blur.base.program);
  glDeleteProgram(renderer->shaders.blur2_with_effects_composite.blur.base.program);
  glDeleteProgram(renderer->shaders.blur2_with_effects_composite_corners.blur.base.program);
  glDeleteProgram(renderer->shaders.shell_blur.composite.blur.base.program);
  glDeleteProgram(renderer->shaders.shell_fill.composite.blur.base.program);
  glDeleteProgram(renderer->effect_light_program);
  pop_fx_debug(renderer);
}

static void fx_renderer_destroy(struct wlr_renderer* wlr_renderer) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  fx_effect_shader_unref(renderer->animation_shadow_horizontal);
  fx_effect_shader_unref(renderer->animation_shadow_vertical);

  TRACY_GPU_CONTEXT_DESTROY(renderer->tracy_data);

  wlr_egl_make_current(renderer->egl, NULL);

  struct fx_texture *tex, *tex_tmp;
  wl_list_for_each_safe(tex, tex_tmp, &renderer->textures, link) { fx_texture_destroy(tex); }

  struct fx_lut_texture *lut, *lut_tmp;
  wl_list_for_each_safe(lut, lut_tmp, &renderer->lut_textures, link) { fx_lut_texture_destroy(lut); }

  struct fx_offscreen_buffers *fbos, *fbos_tmp;
  wl_list_for_each_safe(fbos, fbos_tmp, &renderer->offscreen_buffers, link) { fx_offscreen_buffers_destroy(fbos); }

  while (!wl_list_empty(&renderer->buffers)) {
    struct fx_framebuffer* buffer = wl_container_of(renderer->buffers.next, buffer, link);
    if (buffer->owned) {
      wlr_buffer_drop(buffer->buffer);
    } else {
      fx_framebuffer_destroy(buffer);
    }
  }

  free_shaders(renderer);

  if (renderer->exts.KHR_debug) {
    glDisable(GL_DEBUG_OUTPUT_KHR);
    renderer->procs.glDebugMessageCallbackKHR(NULL, NULL);
  }

  wlr_egl_unset_current(renderer->egl);
  wlr_egl_destroy(renderer->egl);

  wlr_drm_format_set_finish(&renderer->shm_texture_formats);
  wlr_drm_format_set_finish(&renderer->render_formats);
  wlr_drm_format_set_finish(&renderer->readback_formats);

  if (renderer->drm_fd >= 0) {
    close(renderer->drm_fd);
  }

  free(renderer);
}

static struct wlr_render_pass* begin_buffer_pass_with_output(
    struct wlr_renderer* wlr_renderer, struct wlr_buffer* wlr_buffer, const struct wlr_buffer_pass_options* options,
    struct fx_offscreen_buffers* output_buffers, enum wlr_color_transfer_function pq_sdr_transfer,
    bool offscreen_composition
) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);

  struct wlr_egl_context prev_ctx = {0};
  if (!wlr_egl_make_current(renderer->egl, &prev_ctx)) {
    return NULL;
  }

  TRACY_BOTH_ZONES_START(renderer);

  struct fx_render_timer* timer = NULL;
  if (options->timer) {
    timer = fx_get_render_timer(options->timer);
    clock_gettime(CLOCK_MONOTONIC, &timer->cpu_start);
  }

  struct fx_framebuffer* buffer = fx_framebuffer_get_or_create(renderer, wlr_buffer);
  if (!buffer) {
    wlr_egl_restore_context(&prev_ctx);
    TRACY_BOTH_ZONES_END_FAIL;
    return NULL;
  }

  struct fx_gles_render_pass* pass = fx_begin_buffer_pass(
      buffer, &prev_ctx, timer, options->signal_timeline, options->signal_point, options->color_transform,
      output_buffers, pq_sdr_transfer, offscreen_composition
  );
  if (!pass) {
    wlr_egl_restore_context(&prev_ctx);
    TRACY_BOTH_ZONES_END_FAIL;
    return NULL;
  }

  TRACY_BOTH_ZONES_END;
  // Opened after this function's zone ends: GPU zones must nest, and this one
  // stays open until render_pass_submit.
  TRACY_FN(
      tracy_gpu_zone_begin(renderer->tracy_data, &pass->frame_gpu_zone, __LINE__, __FILE__, __func__, "fx_render_pass");
  )

  return &pass->base;
}

static struct wlr_render_pass* begin_buffer_pass(
    struct wlr_renderer* wlr_renderer, struct wlr_buffer* wlr_buffer, const struct wlr_buffer_pass_options* options
) {
  struct wlr_render_pass* pass = begin_buffer_pass_with_output(
      wlr_renderer, wlr_buffer, options, NULL, WLR_COLOR_TRANSFER_FUNCTION_GAMMA22, false
  );
  // Outputs use fx_renderer_begin_output_buffer_pass. Other callers here render into buffers a client reads
  // (capture destinations); fx_framebuffer_copy clears the flag for its internal targets.
  if (pass != NULL && options->signal_timeline == NULL) {
    fx_get_render_pass(pass)->implicit_sync_target = true;
  }
  return pass;
}

static struct wlr_render_pass* begin_output_buffer_pass(
    struct wlr_output* output, struct wlr_buffer* buffer, const struct wlr_buffer_pass_options* options,
    bool offscreen_composition
) {
  if (output == NULL || buffer == NULL || output->renderer == NULL || !wlr_renderer_is_fx(output->renderer)) {
    return NULL;
  }

  const struct wlr_buffer_pass_options default_options = {0};
  if (options == NULL) {
    options = &default_options;
  }

  struct fx_offscreen_buffers* output_buffers = NULL;
  if (options->color_transform != NULL || offscreen_composition) {
    output_buffers = fx_offscreen_buffers_try_get(output);
    if (output_buffers != NULL) {
      output_buffers->allocator = output->allocator;
      // Encoded SDR and linear HDR targets cannot seed one another.
      if (options->color_transform != NULL) {
        output_buffers->sdr_composition_valid = false;
      } else {
        output_buffers->blend_valid = false;
        output_buffers->sdr_capture_generation = 0;
      }
    } else if (offscreen_composition) {
      // Do not silently resume the output-image sampling path on failure.
      return NULL;
    }
  } else {
    // Direct rendering bypasses both shared targets. Their previous contents
    // cannot seed a later incremental offscreen pass.
    fx_offscreen_buffers_invalidate_blend(output);
  }

  struct wlr_render_pass* pass = begin_buffer_pass_with_output(
      output->renderer, buffer, options, output_buffers, fx_output_get_sdr_transfer_function(output),
      offscreen_composition
  );
  if (pass != NULL) {
    fx_get_render_pass(pass)->output_target = true;
  }
  return pass;
}

struct wlr_render_pass* fx_renderer_begin_output_buffer_pass(
    struct wlr_output* output, struct wlr_buffer* buffer, const struct wlr_buffer_pass_options* options
) {
  return begin_output_buffer_pass(output, buffer, options, false);
}

struct wlr_render_pass* fx_renderer_begin_offscreen_output_buffer_pass(
    struct wlr_output* output, struct wlr_buffer* buffer, const struct wlr_buffer_pass_options* options
) {
  return begin_output_buffer_pass(output, buffer, options, true);
}

bool fx_renderer_ignores_implicit_fences(struct wlr_renderer* renderer) {
  return renderer == NULL || !wlr_renderer_is_fx(renderer) || fx_get_renderer(renderer)->egl->ignores_implicit_fences;
}

void fx_renderer_set_nvidia_sync_workaround(struct wlr_renderer* renderer, bool enabled) {
  fx_get_renderer(renderer)->nvidia_sync_workaround = enabled;
}

void fx_renderer_set_corner_shape(struct wlr_renderer* renderer, enum fx_corner_shape shape) {
  fx_get_renderer(renderer)->corner_shape = shape;
}

GLuint fx_renderer_get_buffer_fbo(struct wlr_renderer* wlr_renderer, struct wlr_buffer* wlr_buffer) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  GLuint fbo = 0;

  struct wlr_egl_context prev_ctx = {0};
  if (!wlr_egl_make_current(renderer->egl, &prev_ctx)) {
    return 0;
  }

  struct fx_framebuffer* buffer = fx_framebuffer_get_or_create(renderer, wlr_buffer);
  if (buffer) {
    fbo = fx_framebuffer_get_fbo(buffer);
  }

  wlr_egl_restore_context(&prev_ctx);
  return fbo;
}

static struct wlr_render_timer* fx_render_timer_create(struct wlr_renderer* wlr_renderer) {
  struct fx_renderer* renderer = fx_get_renderer(wlr_renderer);
  if (!renderer->exts.EXT_disjoint_timer_query) {
    wlr_log(WLR_ERROR, "can't create timer, EXT_disjoint_timer_query not available");
    return NULL;
  }

  struct fx_render_timer* timer = calloc(1, sizeof(*timer));
  if (!timer) {
    return NULL;
  }
  timer->base.impl = &render_timer_impl;
  timer->renderer = renderer;

  struct wlr_egl_context prev_ctx;
  wlr_egl_make_current(renderer->egl, &prev_ctx);
  renderer->procs.glGenQueriesEXT(1, &timer->id);
  wlr_egl_restore_context(&prev_ctx);

  return &timer->base;
}

static int fx_get_render_time(struct wlr_render_timer* wlr_timer) {
  struct fx_render_timer* timer = fx_get_render_timer(wlr_timer);
  struct fx_renderer* renderer = timer->renderer;

  struct wlr_egl_context prev_ctx;
  wlr_egl_make_current(renderer->egl, &prev_ctx);

  GLint64 disjoint;
  renderer->procs.glGetInteger64vEXT(GL_GPU_DISJOINT_EXT, &disjoint);
  if (disjoint) {
    wlr_log(WLR_ERROR, "a disjoint operation occurred and the render timer is invalid");
    wlr_egl_restore_context(&prev_ctx);
    return -1;
  }

  GLuint available = GL_FALSE;
  renderer->procs.glGetQueryObjectuivEXT(timer->id, GL_QUERY_RESULT_AVAILABLE_EXT, &available);
  if (!available) {
    wlr_log(WLR_ERROR, "timer was read too early, gpu isn't done!");
    wlr_egl_restore_context(&prev_ctx);
    return -1;
  }

  GLuint64 gl_render_end;
  renderer->procs.glGetQueryObjectui64vEXT(timer->id, GL_QUERY_RESULT_EXT, &gl_render_end);

  int64_t cpu_nsec_total = timespec_to_nsec(&timer->cpu_end) - timespec_to_nsec(&timer->cpu_start);

  wlr_egl_restore_context(&prev_ctx);
  return gl_render_end - timer->gl_cpu_end + cpu_nsec_total;
}

static void fx_render_timer_destroy(struct wlr_render_timer* wlr_timer) {
  struct fx_render_timer* timer = wl_container_of(wlr_timer, timer, base);
  struct fx_renderer* renderer = timer->renderer;

  struct wlr_egl_context prev_ctx;
  wlr_egl_make_current(renderer->egl, &prev_ctx);
  renderer->procs.glDeleteQueriesEXT(1, &timer->id);
  wlr_egl_restore_context(&prev_ctx);
  free(timer);
}

static const struct wlr_renderer_impl renderer_impl = {
    .destroy = fx_renderer_destroy,
    .get_texture_formats = fx_get_texture_formats,
    .get_render_formats = fx_get_render_formats,
    .get_drm_fd = fx_get_drm_fd,
    .texture_from_buffer = fx_texture_from_buffer,
    .begin_buffer_pass = begin_buffer_pass,
    .render_timer_create = fx_render_timer_create,
};

static const struct wlr_render_timer_impl render_timer_impl = {
    .get_duration_ns = fx_get_render_time,
    .destroy = fx_render_timer_destroy,
};

void push_fx_debug_(struct fx_renderer* renderer, const char* file, const char* func) {
  if (!renderer->procs.glPushDebugGroupKHR) {
    return;
  }

  int len = snprintf(NULL, 0, "%s:%s", file, func) + 1;
  char str[len];
  snprintf(str, len, "%s:%s", file, func);
  renderer->procs.glPushDebugGroupKHR(GL_DEBUG_SOURCE_APPLICATION_KHR, 1, -1, str);
}

void pop_fx_debug(struct fx_renderer* renderer) {
  if (renderer->procs.glPopDebugGroupKHR) {
    renderer->procs.glPopDebugGroupKHR();
  }
}

static enum wlr_log_importance fx_log_importance_to_wlr(GLenum type) {
  switch (type) {
  case GL_DEBUG_TYPE_ERROR_KHR:
    return WLR_ERROR;
  case GL_DEBUG_TYPE_DEPRECATED_BEHAVIOR_KHR:
    return WLR_DEBUG;
  case GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR_KHR:
    return WLR_ERROR;
  case GL_DEBUG_TYPE_PORTABILITY_KHR:
    return WLR_DEBUG;
  case GL_DEBUG_TYPE_PERFORMANCE_KHR:
    return WLR_DEBUG;
  case GL_DEBUG_TYPE_OTHER_KHR:
    return WLR_DEBUG;
  case GL_DEBUG_TYPE_MARKER_KHR:
    return WLR_DEBUG;
  case GL_DEBUG_TYPE_PUSH_GROUP_KHR:
    return WLR_DEBUG;
  case GL_DEBUG_TYPE_POP_GROUP_KHR:
    return WLR_DEBUG;
  default:
    return WLR_DEBUG;
  }
}

static void
fx_log(GLenum src, GLenum type, GLuint id, GLenum severity, GLsizei len, const GLchar* msg, const void* user) {
  _wlr_log(fx_log_importance_to_wlr(type), "[GLES2] %s", msg);
}

static struct wlr_renderer* renderer_autocreate(struct wlr_backend* backend, int drm_fd, bool gbm_only) {
  bool own_drm_fd = false;
  if (!open_preferred_drm_fd(backend, &drm_fd, &own_drm_fd)) {
    wlr_log(WLR_ERROR, "Cannot create GLES2 renderer: no DRM FD available");
    return NULL;
  }

  struct wlr_egl* egl = gbm_only ? wlr_egl_create_with_drm_fd_gbm(drm_fd) : wlr_egl_create_with_drm_fd(drm_fd);
  if (own_drm_fd && drm_fd >= 0) {
    close(drm_fd);
  }
  if (egl == NULL) {
    wlr_log(WLR_ERROR, "Could not initialize EGL");
    return NULL;
  }

  struct wlr_renderer* renderer = fx_renderer_create_egl(egl);
  if (!renderer) {
    wlr_log(WLR_ERROR, "Failed to create the FX renderer");
    wlr_egl_destroy(egl);
    return NULL;
  }

  return renderer;
}

struct wlr_renderer* fx_renderer_create_with_drm_fd(int drm_fd) {
  assert(drm_fd >= 0);

  return renderer_autocreate(NULL, drm_fd, false);
}

struct wlr_renderer* fx_renderer_create_with_drm_fd_gbm(int drm_fd) {
  assert(drm_fd >= 0);

  return renderer_autocreate(NULL, drm_fd, true);
}

struct wlr_renderer* fx_renderer_create(struct wlr_backend* backend) { return renderer_autocreate(backend, -1, false); }

static bool link_shaders(struct fx_renderer* renderer) {
  // quad fragment shader
  if (!link_quad_program(&renderer->shaders.quad, false)) {
    wlr_log(WLR_ERROR, "Could not link quad shader");
    goto error;
  }

  // quad clip fragment shader
  if (!link_quad_program(&renderer->shaders.quad_clip, true)) {
    wlr_log(WLR_ERROR, "Could not link quad clip shader");
    goto error;
  }

  // quad fragment shader with gradients
  if (!link_quad_grad_program(&renderer->shaders.quad_grad, 16)) {
    wlr_log(WLR_ERROR, "Could not link quad grad shader");
    goto error;
  }

  if (!link_quad_grad_round_program(&renderer->shaders.quad_grad_round, 16)) {
    wlr_log(WLR_ERROR, "Could not link quad grad round shader");
    goto error;
  }

  if (!link_quad_round_program(&renderer->shaders.quad_round)) {
    wlr_log(WLR_ERROR, "Could not link quad round shader");
    goto error;
  }

  if (!link_border_program(&renderer->shaders.border)) {
    wlr_log(WLR_ERROR, "Could not link border shader");
    goto error;
  }

  // Basic fragment shaders
  if (!link_tex_program(&renderer->shaders.tex_rgba, SHADER_SOURCE_TEXTURE_RGBA, false, false, false)) {
    wlr_log(WLR_ERROR, "Could not link tex_RGBA shader");
    goto error;
  }
  if (!link_tex_program(&renderer->shaders.tex_rgbx, SHADER_SOURCE_TEXTURE_RGBX, false, false, false)) {
    wlr_log(WLR_ERROR, "Could not link tex_RGBX shader");
    goto error;
  }
  if (!link_tex_program(&renderer->shaders.tex_ext, SHADER_SOURCE_TEXTURE_EXTERNAL, false, false, false)) {
    wlr_log(WLR_ERROR, "Could not link tex_EXTERNAL shader");
    goto error;
  }

  // Effects fragment shaders
  if (!link_tex_program(&renderer->shaders.tex_effects_rgba, SHADER_SOURCE_TEXTURE_RGBA, true, false, false)) {
    wlr_log(WLR_ERROR, "Could not link tex_effects_RGBA shader");
    goto error;
  }
  if (!link_tex_program(&renderer->shaders.tex_effects_rgbx, SHADER_SOURCE_TEXTURE_RGBX, true, false, false)) {
    wlr_log(WLR_ERROR, "Could not link tex_effects_RGBX shader");
    goto error;
  }
  if (!link_tex_program(&renderer->shaders.tex_effects_ext, SHADER_SOURCE_TEXTURE_EXTERNAL, true, false, false)) {
    wlr_log(WLR_ERROR, "Could not link tex_effects_EXTERNAL shader");
    goto error;
  }

  // Sample-clamp fragment shaders for fractionally cropped surfaces
  if (!link_tex_program(&renderer->shaders.tex_clamp_rgba, SHADER_SOURCE_TEXTURE_RGBA, false, true, false)) {
    wlr_log(WLR_ERROR, "Could not link tex_clamp_RGBA shader");
    goto error;
  }
  if (!link_tex_program(&renderer->shaders.tex_clamp_rgbx, SHADER_SOURCE_TEXTURE_RGBX, false, true, false)) {
    wlr_log(WLR_ERROR, "Could not link tex_clamp_RGBX shader");
    goto error;
  }
  if (!link_tex_program(&renderer->shaders.tex_clamp_ext, SHADER_SOURCE_TEXTURE_EXTERNAL, false, true, false)) {
    wlr_log(WLR_ERROR, "Could not link tex_clamp_EXTERNAL shader");
    goto error;
  }
  if (!link_tex_program(&renderer->shaders.tex_clamp_effects_rgba, SHADER_SOURCE_TEXTURE_RGBA, true, true, false)) {
    wlr_log(WLR_ERROR, "Could not link tex_clamp_effects_RGBA shader");
    goto error;
  }
  if (!link_tex_program(&renderer->shaders.tex_clamp_effects_rgbx, SHADER_SOURCE_TEXTURE_RGBX, true, true, false)) {
    wlr_log(WLR_ERROR, "Could not link tex_clamp_effects_RGBX shader");
    goto error;
  }
  if (!link_tex_program(&renderer->shaders.tex_clamp_effects_ext, SHADER_SOURCE_TEXTURE_EXTERNAL, true, true, false)) {
    wlr_log(WLR_ERROR, "Could not link tex_clamp_effects_EXTERNAL shader");
    goto error;
  }

  // Box (area) downsample fragment shaders for minified sources
  if (!link_tex_program(&renderer->shaders.tex_box_rgba, SHADER_SOURCE_TEXTURE_RGBA, false, false, true)) {
    wlr_log(WLR_ERROR, "Could not link tex_box_RGBA shader");
    goto error;
  }
  if (!link_tex_program(&renderer->shaders.tex_box_rgbx, SHADER_SOURCE_TEXTURE_RGBX, false, false, true)) {
    wlr_log(WLR_ERROR, "Could not link tex_box_RGBX shader");
    goto error;
  }
  if (!link_tex_program(&renderer->shaders.tex_box_ext, SHADER_SOURCE_TEXTURE_EXTERNAL, false, false, true)) {
    wlr_log(WLR_ERROR, "Could not link tex_box_EXTERNAL shader");
    goto error;
  }
  if (!link_tex_program(&renderer->shaders.tex_box_effects_rgba, SHADER_SOURCE_TEXTURE_RGBA, true, false, true)) {
    wlr_log(WLR_ERROR, "Could not link tex_box_effects_RGBA shader");
    goto error;
  }
  if (!link_tex_program(&renderer->shaders.tex_box_effects_rgbx, SHADER_SOURCE_TEXTURE_RGBX, true, false, true)) {
    wlr_log(WLR_ERROR, "Could not link tex_box_effects_RGBX shader");
    goto error;
  }
  if (!link_tex_program(&renderer->shaders.tex_box_effects_ext, SHADER_SOURCE_TEXTURE_EXTERNAL, true, false, true)) {
    wlr_log(WLR_ERROR, "Could not link tex_box_effects_EXTERNAL shader");
    goto error;
  }
  if (!link_tex_program(&renderer->shaders.tex_box_clamp_rgba, SHADER_SOURCE_TEXTURE_RGBA, false, true, true)) {
    wlr_log(WLR_ERROR, "Could not link tex_box_clamp_RGBA shader");
    goto error;
  }
  if (!link_tex_program(&renderer->shaders.tex_box_clamp_rgbx, SHADER_SOURCE_TEXTURE_RGBX, false, true, true)) {
    wlr_log(WLR_ERROR, "Could not link tex_box_clamp_RGBX shader");
    goto error;
  }
  if (!link_tex_program(&renderer->shaders.tex_box_clamp_ext, SHADER_SOURCE_TEXTURE_EXTERNAL, false, true, true)) {
    wlr_log(WLR_ERROR, "Could not link tex_box_clamp_EXTERNAL shader");
    goto error;
  }
  if (!link_tex_program(&renderer->shaders.tex_box_clamp_effects_rgba, SHADER_SOURCE_TEXTURE_RGBA, true, true, true)) {
    wlr_log(WLR_ERROR, "Could not link tex_box_clamp_effects_RGBA shader");
    goto error;
  }
  if (!link_tex_program(&renderer->shaders.tex_box_clamp_effects_rgbx, SHADER_SOURCE_TEXTURE_RGBX, true, true, true)) {
    wlr_log(WLR_ERROR, "Could not link tex_box_clamp_effects_RGBX shader");
    goto error;
  }
  if (!link_tex_program(
          &renderer->shaders.tex_box_clamp_effects_ext, SHADER_SOURCE_TEXTURE_EXTERNAL, true, true, true
      )) {
    wlr_log(WLR_ERROR, "Could not link tex_box_clamp_effects_EXTERNAL shader");
    goto error;
  }
  if (!link_output_program(&renderer->shaders.output)) {
    wlr_log(WLR_ERROR, "Could not link output shader");
    goto error;
  }

  // box shadow shader
  if (!link_box_shadow_program(&renderer->shaders.box_shadow)) {
    wlr_log(WLR_ERROR, "Could not link box shadow shader");
    goto error;
  }

  // Blur shaders
  if (!link_blur1_program(&renderer->shaders.blur1)) {
    wlr_log(WLR_ERROR, "Could not link blur1 shader");
    goto error;
  }
  if (!link_blur2_program(&renderer->shaders.blur2)) {
    wlr_log(WLR_ERROR, "Could not link blur2 shader");
    goto error;
  }
  if (!link_blur2_with_effects_program(&renderer->shaders.blur2_with_effects)) {
    wlr_log(WLR_ERROR, "Could not link blur2_with_effects shader");
    goto error;
  }
  if (!link_blur2_composite_program(&renderer->shaders.blur2_composite, false, false)) {
    wlr_log(WLR_ERROR, "Could not link blur2_composite shader");
    goto error;
  }
  if (!link_blur2_composite_program(&renderer->shaders.blur2_composite_corners, false, true)) {
    wlr_log(WLR_ERROR, "Could not link blur2_composite_corners shader");
    goto error;
  }
  if (!link_blur2_composite_program(&renderer->shaders.blur2_with_effects_composite, true, false)) {
    wlr_log(WLR_ERROR, "Could not link blur2_with_effects_composite shader");
    goto error;
  }
  if (!link_blur2_composite_program(&renderer->shaders.blur2_with_effects_composite_corners, true, true)) {
    wlr_log(WLR_ERROR, "Could not link blur2_with_effects_composite_corners shader");
    goto error;
  }
  if (!link_shell_composite_program(&renderer->shaders.shell_blur, true)
      || !link_shell_composite_program(&renderer->shaders.shell_fill, false)) {
    wlr_log(WLR_ERROR, "Could not link shell material shaders");
    goto error;
  }

  return true;

error:
  free_shaders(renderer);
  return false;
}

struct wlr_renderer* fx_renderer_create_egl(struct wlr_egl* egl) {
  if (!wlr_egl_make_current(egl, NULL)) {
    return NULL;
  }

  const char* exts_str = (const char*)glGetString(GL_EXTENSIONS);
  if (exts_str == NULL) {
    wlr_log(WLR_ERROR, "Failed to get GL_EXTENSIONS");
    return NULL;
  }

  struct fx_renderer* renderer = calloc(1, sizeof(struct fx_renderer));
  if (renderer == NULL) {
    return NULL;
  }
  wlr_renderer_init(&renderer->wlr_renderer, &renderer_impl, WLR_BUFFER_CAP_DMABUF);
  renderer->wlr_renderer.color_encodings = 0;
  renderer->wlr_renderer.features.input_color_transform = true;
  renderer->wlr_renderer.features.output_color_transform = false;

  wl_list_init(&renderer->buffers);
  wl_list_init(&renderer->textures);
  wl_list_init(&renderer->offscreen_buffers);
  wl_list_init(&renderer->lut_textures);

  renderer->egl = egl;
  renderer->exts_str = exts_str;
  renderer->drm_fd = -1;

  wlr_log(WLR_INFO, "Creating umbrielfx renderer");
  const char* gl_version = (const char*)glGetString(GL_VERSION);
  wlr_log(WLR_INFO, "Using %s", gl_version);
  int gles_major = 0;
  const bool is_gles3 = gl_version != NULL && sscanf(gl_version, "OpenGL ES %d", &gles_major) == 1 && gles_major >= 3;
  renderer->is_gles3 = is_gles3;
  renderer->nvidia_sync_workaround = true;
  renderer->corner_shape = FX_CORNER_SHAPE_SMOOTH;
  wlr_log(WLR_INFO, "GL vendor: %s", glGetString(GL_VENDOR));
  wlr_log(WLR_INFO, "GL renderer: %s", glGetString(GL_RENDERER));
  wlr_log(WLR_INFO, "Supported FX extensions: %s", exts_str);

  if (!renderer->egl->exts.EXT_image_dma_buf_import) {
    wlr_log(WLR_ERROR, "EGL_EXT_image_dma_buf_import not supported");
    free(renderer);
    return NULL;
  }
  if (!check_gl_ext(exts_str, "GL_EXT_texture_format_BGRA8888")) {
    wlr_log(WLR_ERROR, "BGRA8888 format not supported by GLES2");
    free(renderer);
    return NULL;
  }
  if (!check_gl_ext(exts_str, "GL_EXT_unpack_subimage")) {
    wlr_log(WLR_ERROR, "GL_EXT_unpack_subimage not supported");
    free(renderer);
    return NULL;
  }

  renderer->exts.EXT_read_format_bgra = check_gl_ext(exts_str, "GL_EXT_read_format_bgra");
  renderer->exts.OES_rgb8_rgba8 = check_gl_ext(exts_str, "GL_OES_rgb8_rgba8");

  renderer->exts.EXT_texture_type_2_10_10_10_REV =
      is_gles3 || check_gl_ext(exts_str, "GL_EXT_texture_type_2_10_10_10_REV");

  renderer->exts.OES_texture_half_float_linear = check_gl_ext(exts_str, "GL_OES_texture_half_float_linear");
  renderer->exts.half_float_linear = is_gles3 || renderer->exts.OES_texture_half_float_linear;

  renderer->exts.EXT_texture_norm16 = check_gl_ext(exts_str, "GL_EXT_texture_norm16");

  if (check_gl_ext(exts_str, "GL_KHR_debug")) {
    renderer->exts.KHR_debug = true;
    load_gl_proc(&renderer->procs.glDebugMessageCallbackKHR, "glDebugMessageCallbackKHR");
    load_gl_proc(&renderer->procs.glDebugMessageControlKHR, "glDebugMessageControlKHR");
  }

  // TODO: the rest of the gl checks
  if (check_gl_ext(exts_str, "GL_OES_EGL_image_external")) {
    renderer->exts.OES_egl_image_external = true;
    load_gl_proc(&renderer->procs.glEGLImageTargetTexture2DOES, "glEGLImageTargetTexture2DOES");
  }

  if (check_gl_ext(exts_str, "GL_OES_EGL_image")) {
    renderer->exts.OES_egl_image = true;
    load_gl_proc(&renderer->procs.glEGLImageTargetRenderbufferStorageOES, "glEGLImageTargetRenderbufferStorageOES");
  }

  if (check_gl_ext(exts_str, "GL_KHR_robustness")) {
    GLint notif_strategy = 0;
    glGetIntegerv(GL_RESET_NOTIFICATION_STRATEGY_KHR, &notif_strategy);
    switch (notif_strategy) {
    case GL_LOSE_CONTEXT_ON_RESET_KHR:
      wlr_log(WLR_DEBUG, "GPU reset notifications are enabled");
      load_gl_proc(&renderer->procs.glGetGraphicsResetStatusKHR, "glGetGraphicsResetStatusKHR");
      break;
    case GL_NO_RESET_NOTIFICATION_KHR:
      wlr_log(WLR_DEBUG, "GPU reset notifications are disabled");
      break;
    }
  }

  if (check_gl_ext(exts_str, "GL_EXT_disjoint_timer_query")) {
    renderer->exts.EXT_disjoint_timer_query = true;
    load_gl_proc(&renderer->procs.glGenQueriesEXT, "glGenQueriesEXT");
    load_gl_proc(&renderer->procs.glDeleteQueriesEXT, "glDeleteQueriesEXT");
    load_gl_proc(&renderer->procs.glQueryCounterEXT, "glQueryCounterEXT");
    // NVIDIA's GLES driver lacks glGetQueryObjectivEXT, and from GLES 3.0 on the extension leaves
    // glGetInteger64vEXT optional. eglGetProcAddress still returns a no-op stub for either, so pick
    // entry points the driver must provide instead of testing for NULL.
    load_gl_proc(&renderer->procs.glGetQueryObjectuivEXT, "glGetQueryObjectuivEXT");
    load_gl_proc(&renderer->procs.glGetQueryObjectui64vEXT, "glGetQueryObjectui64vEXT");
    load_gl_proc(&renderer->procs.glGetInteger64vEXT, is_gles3 ? "glGetInteger64v" : "glGetInteger64vEXT");
    TRACY_FN(load_gl_proc(&renderer->procs.glGetQueryivEXT, "glGetQueryivEXT");)
  }

  if (renderer->exts.KHR_debug) {
    glEnable(GL_DEBUG_OUTPUT_KHR);
    glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS_KHR);
    renderer->procs.glDebugMessageCallbackKHR(fx_log, NULL);

    // Silence unwanted message types
    renderer->procs.glDebugMessageControlKHR(
        GL_DONT_CARE, GL_DEBUG_TYPE_POP_GROUP_KHR, GL_DONT_CARE, 0, NULL, GL_FALSE
    );
    renderer->procs.glDebugMessageControlKHR(
        GL_DONT_CARE, GL_DEBUG_TYPE_PUSH_GROUP_KHR, GL_DONT_CARE, 0, NULL, GL_FALSE
    );
  }

  push_fx_debug(renderer);

  TRACY_FN(renderer->tracy_data = TRACY_GPU_CONTEXT_NEW(renderer);)

  // Link all shaders
  if (!link_shaders(renderer)) {
    goto error;
  }

  pop_fx_debug(renderer);

  wlr_log(WLR_INFO, "FX RENDERER: Shaders Initialized Successfully");

  wlr_egl_unset_current(renderer->egl);

  get_fx_shm_formats(renderer, &renderer->shm_texture_formats);
  init_render_formats(renderer);
  const struct wlr_drm_format_set* render_formats = wlr_egl_get_dmabuf_render_formats(renderer->egl);
  renderer->wlr_renderer.features.output_color_transform =
      wlr_drm_format_set_get(render_formats, DRM_FORMAT_ABGR16161616F) != NULL;

  int drm_fd = wlr_renderer_get_drm_fd(&renderer->wlr_renderer);
  uint64_t cap_syncobj_timeline;
  if (drm_fd >= 0 && drmGetCap(drm_fd, DRM_CAP_SYNCOBJ_TIMELINE, &cap_syncobj_timeline) == 0) {
    renderer->wlr_renderer.features.timeline =
        egl->procs.eglDupNativeFenceFDANDROID && egl->procs.eglWaitSyncKHR && cap_syncobj_timeline != 0;
  }

  return &renderer->wlr_renderer;

error:
  pop_fx_debug(renderer);

  if (renderer->exts.KHR_debug) {
    glDisable(GL_DEBUG_OUTPUT_KHR);
    renderer->procs.glDebugMessageCallbackKHR(NULL, NULL);
  }

  wlr_egl_unset_current(renderer->egl);

  free(renderer);
  return NULL;
}
