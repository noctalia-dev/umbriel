#include "corner_shape_glsl_src.h"
#include "effect_light_frag_src.h"
#include "render/color.h"
#include "render/egl.h"
#include "render/fx_renderer/animation_history.h"
#include "render/fx_renderer/corner_shape.h"
#include "render/fx_renderer/effect.h"
#include "render/fx_renderer/fx_renderer.h"
#include "render/fx_renderer/shaders.h"
#include "render/pass.h"
#include "render/tracy.h"
#include "umbrielfx/render/fx_renderer/fx_offscreen_buffers.h"
#include "umbrielfx/render/fx_renderer/fx_renderer.h"
#include "umbrielfx/types/fx/blur_data.h"
#include "umbrielfx/types/wlr_scene.h"
#include "util/matrix.h"

#include <GLES2/gl2ext.h>
#include <assert.h>
#include <drm_fourcc.h>
#include <errno.h>
#include <linux/dma-buf.h>
#include <math.h>
#include <pixman.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#include <wlr/render/allocator.h>
#include <wlr/render/drm_syncobj.h>
#include <wlr/types/wlr_output.h>
#include <wlr/util/log.h>
#include <wlr/util/region.h>
#include <wlr/util/transform.h>

#define MAX_QUADS 86 // 4kb

// Source decode selectors shared with tex.frag; they extend wlroots'
// wlr_color_transfer_function values, which stop at BT.1886.
#define FX_TRANSFER_FUNCTION_POWER 32
#define FX_TRANSFER_FUNCTION_LUT 64
#define FX_TRANSFER_FUNCTION_ICC_LUT 128

struct fx_render_texture_options fx_render_texture_options_default(const struct wlr_render_texture_options* base) {
  struct fx_render_texture_options options = {
      .corners = {0},
      .discard_transparent = 0.0F,
      .clip_box = NULL,
      .clipped_region = {0},
  };
  memcpy(&options.base, base, sizeof(*base));
  return options;
}

struct fx_render_rect_options fx_render_rect_options_default(const struct wlr_render_rect_options* base) {
  struct fx_render_rect_options options = {
      .base = *base,
      .clipped_region = {
          .area = {.0, .0, .0, .0},
          .corners = {0},
      },
  };
  return options;
}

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

// Returns the DRM format that offscreen effect buffers should use for an
// output buffer format.
static uint32_t effect_buffer_format(struct fx_renderer* renderer, uint32_t output_format, bool linear, bool alpha) {
  const bool ten_bit_output = output_format == DRM_FORMAT_XRGB2101010 || output_format == DRM_FORMAT_XBGR2101010;

  const bool fp16_renderable = renderer->wlr_renderer.features.output_color_transform;
  const bool sdr10_fp16 = ten_bit_output && fp16_renderable && renderer->exts.half_float_linear;

  const bool use_fp16 = linear || sdr10_fp16;
  if (use_fp16) {
    return DRM_FORMAT_ABGR16161616F;
  }

  return alpha ? DRM_FORMAT_ABGR8888 : DRM_FORMAT_XBGR8888;
}

static uint32_t offscreen_buffer_format(const struct fx_gles_render_pass* pass, bool alpha) {
  return effect_buffer_format(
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

static int blur_level_dim(int size, int divisor) {
  const int dim = (size + divisor - 1) / divisor;
  return dim > 0 ? dim : 1;
}

bool fx_renderer_optimized_blur_ready(struct wlr_output* output, struct wlr_buffer* buffer, bool needs_no_blur) {
  const struct fx_offscreen_buffers* fbos = fx_offscreen_buffers_lookup(output);
  struct wlr_dmabuf_attributes dmabuf;
  if (fbos == NULL
      || !wlr_buffer_get_dmabuf(buffer, &dmabuf)
      || !fbos->optimized_blur_valid
      || fbos->optimized_blur_sdr_tf != 0) {
    return false;
  }
  const uint32_t format = effect_buffer_format(fbos->renderer, dmabuf.format, false, false);
  const int half_w = blur_level_dim(buffer->width, 2);
  const int half_h = blur_level_dim(buffer->height, 2);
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
  const uint32_t format = offscreen_buffer_format(pass, alpha);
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

static struct fx_framebuffer*
acquire_scratch_buffer(struct fx_gles_render_pass* pass, bool alpha, int width, int height) {
  struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  if (fbos == NULL) {
    pass->animation_failed = true;
    return NULL;
  }
  const uint32_t format = offscreen_buffer_format(pass, alpha);
  struct fx_framebuffer* fb = fx_scratch_acquire(fbos, width, height, format);
  fx_framebuffer_bind(pass->buffer);
  if (fb == NULL) {
    pass->animation_failed = true;
    wlr_log(WLR_ERROR, "Failed to acquire scratch framebuffer");
    return NULL;
  }
  return fb;
}

struct fx_animation_output_history {
  struct wl_list link;
  struct wlr_output* output;
  unsigned role;
  struct fx_renderer* renderer;
  struct wl_listener output_destroy;
  struct wl_listener renderer_destroy;
  struct fx_framebuffer* buffers[2];
  unsigned previous;
  bool valid;
  bool allocation_failed;
  uint32_t format;
  enum wl_output_transform transform;
  // The last result of a cacheable composite (fx_effect_composite.cache),
  // valid once the pass that drew it submitted.
  struct fx_framebuffer* result;
  struct fx_effect_cache_key result_key;
  enum wlr_color_transfer_function result_sdr_tf;
  bool result_linear;
  bool result_valid;
  // The key of the last cacheable composite; a result is kept only when the
  // next one repeats it.
  struct fx_effect_cache_key last_key;
  bool has_last_key;
};

struct fx_animation_history_update {
  struct wl_list link;
  struct fx_animation_output_history* history;
  unsigned previous;
  // Commits `result_key` instead of promoting `previous`.
  bool result;
  struct fx_effect_cache_key result_key;
  enum wlr_color_transfer_function result_sdr_tf;
  bool result_linear;
};

static void animation_history_drop_buffer(struct fx_framebuffer** buffer) {
  if (*buffer == NULL) {
    return;
  }
  wlr_buffer_drop((*buffer)->buffer);
  *buffer = NULL;
}

static void animation_output_history_drop_buffers(struct fx_animation_output_history* output_history) {
  animation_history_drop_buffer(&output_history->buffers[0]);
  animation_history_drop_buffer(&output_history->buffers[1]);
  animation_history_drop_buffer(&output_history->result);
  output_history->valid = false;
  output_history->result_valid = false;
  output_history->has_last_key = false;
  output_history->allocation_failed = false;
}

static void animation_output_history_destroy(struct fx_animation_output_history* output_history) {
  if (output_history->renderer != NULL) {
    animation_output_history_drop_buffers(output_history);
    wl_list_remove(&output_history->renderer_destroy.link);
  }
  if (output_history->output != NULL) {
    wl_list_remove(&output_history->output_destroy.link);
  }
  wl_list_remove(&output_history->link);
  free(output_history);
}

static void animation_history_handle_output_destroy(struct wl_listener* listener, void* data) {
  struct fx_animation_output_history* output_history = wl_container_of(listener, output_history, output_destroy);
  output_history->output = NULL;
  wl_list_remove(&output_history->output_destroy.link);
  animation_output_history_destroy(output_history);
}

static void animation_history_handle_renderer_destroy(struct wl_listener* listener, void* data) {
  struct fx_animation_output_history* output_history = wl_container_of(listener, output_history, renderer_destroy);
  output_history->renderer = NULL;
  output_history->buffers[0] = NULL;
  output_history->buffers[1] = NULL;
  output_history->result = NULL;
  output_history->valid = false;
  output_history->result_valid = false;
  output_history->has_last_key = false;
  output_history->allocation_failed = false;
  wl_list_remove(&output_history->renderer_destroy.link);
}

void fx_animation_history_init(struct fx_animation_history* history) {
  *history = (struct fx_animation_history){0};
  wl_list_init(&history->outputs);
}

void fx_animation_history_finish(struct fx_animation_history* history) {
  for (unsigned i = 0; i < history->pass_count; ++i) {
    fx_animation_history_finish(&history->passes[i]);
  }
  free(history->passes);
  history->passes = NULL;
  history->pass_count = 0;
  struct fx_animation_output_history *output_history, *tmp;
  wl_list_for_each_safe(output_history, tmp, &history->outputs, link) {
    animation_output_history_destroy(output_history);
  }
  wl_list_init(&history->outputs);
}

void fx_animation_history_reset(struct fx_animation_history* history) { fx_animation_history_finish(history); }

void fx_animation_history_reset_role(struct fx_animation_history* history, struct wlr_output* output, unsigned role) {
  for (unsigned i = 0; i < history->pass_count; ++i) {
    fx_animation_history_reset_role(&history->passes[i], output, role);
  }
  struct fx_animation_output_history *output_history, *tmp;
  wl_list_for_each_safe(output_history, tmp, &history->outputs, link) {
    if (output_history->role == role && (output == NULL || output_history->output == output)) {
      animation_output_history_destroy(output_history);
    }
  }
}

static void animation_output_history_drop_result(struct fx_animation_output_history* output_history) {
  animation_history_drop_buffer(&output_history->result);
  output_history->result_valid = false;
  output_history->has_last_key = false;
}

void fx_animation_history_move(struct fx_animation_history* destination, struct fx_animation_history* source) {
  fx_animation_history_finish(destination);
  destination->passes = source->passes;
  destination->pass_count = source->pass_count;
  source->passes = NULL;
  source->pass_count = 0;
  while (!wl_list_empty(&source->outputs)) {
    struct fx_animation_output_history* output_history = wl_container_of(source->outputs.next, output_history, link);
    wl_list_remove(&output_history->link);
    wl_list_insert(destination->outputs.prev, &output_history->link);
    // A kept result is keyed by its node's inputs, which the destination does not share.
    animation_output_history_drop_result(output_history);
  }
}

void fx_animation_history_drop_results(struct fx_animation_history* history, struct wlr_output* output) {
  struct fx_animation_output_history* output_history;
  wl_list_for_each(output_history, &history->outputs, link) {
    if (output_history->output == output) {
      animation_output_history_drop_result(output_history);
    }
  }
}

bool fx_animation_history_has_results(const struct fx_animation_history* history, const struct wlr_output* output) {
  const struct fx_animation_output_history* output_history;
  wl_list_for_each(output_history, &history->outputs, link) {
    if (output_history->output == output && output_history->result != NULL) {
      return true;
    }
  }
  return false;
}

static struct fx_animation_output_history* animation_history_get_output(
    struct fx_animation_history* history, struct wlr_output* output, struct fx_renderer* renderer, unsigned role,
    bool create
) {
  struct fx_animation_output_history* output_history;
  wl_list_for_each(output_history, &history->outputs, link) {
    if (output_history->output == output && output_history->role == role) {
      if (output_history->renderer == renderer) {
        return output_history;
      }
      if (output_history->renderer != NULL) {
        animation_output_history_drop_buffers(output_history);
        wl_list_remove(&output_history->renderer_destroy.link);
      }
      output_history->renderer = renderer;
      output_history->allocation_failed = false;
      output_history->renderer_destroy.notify = animation_history_handle_renderer_destroy;
      wl_signal_add(&renderer->wlr_renderer.events.destroy, &output_history->renderer_destroy);
      return output_history;
    }
  }
  if (!create) {
    return NULL;
  }
  output_history = calloc(1, sizeof(*output_history));
  if (output_history == NULL) {
    return NULL;
  }
  output_history->output = output;
  output_history->role = role;
  output_history->renderer = renderer;
  output_history->output_destroy.notify = animation_history_handle_output_destroy;
  output_history->renderer_destroy.notify = animation_history_handle_renderer_destroy;
  wl_signal_add(&output->events.destroy, &output_history->output_destroy);
  wl_signal_add(&renderer->wlr_renderer.events.destroy, &output_history->renderer_destroy);
  wl_list_insert(&history->outputs, &output_history->link);
  return output_history;
}

static bool animation_history_matches(
    const struct fx_animation_output_history* output_history, uint32_t format, enum wl_output_transform transform
) {
  return output_history->format == format && output_history->transform == transform;
}

static void animation_history_set_format(
    struct fx_animation_output_history* output_history, uint32_t format, enum wl_output_transform transform
) {
  animation_output_history_drop_buffers(output_history);
  output_history->format = format;
  output_history->transform = transform;
}

static struct fx_animation_history_update*
animation_history_get_update(struct fx_gles_render_pass* pass, struct fx_animation_output_history* output_history) {
  struct fx_animation_history_update* update;
  wl_list_for_each(update, &pass->animation_history_updates, link) {
    if (update->history == output_history) {
      return update;
    }
  }
  update = calloc(1, sizeof(*update));
  if (update == NULL) {
    return NULL;
  }
  update->history = output_history;
  wl_list_insert(pass->animation_history_updates.prev, &update->link);
  return update;
}

static bool animation_history_queue_update(
    struct fx_gles_render_pass* pass, struct fx_animation_output_history* output_history, unsigned previous
) {
  struct fx_animation_history_update* update = animation_history_get_update(pass, output_history);
  if (update == NULL) {
    return false;
  }
  update->previous = previous;
  return true;
}

static bool animation_history_queue_result(
    struct fx_gles_render_pass* pass, struct fx_animation_output_history* output_history,
    const struct fx_effect_cache_key* key, enum wlr_color_transfer_function sdr_tf, bool linear
) {
  struct fx_animation_history_update* update = animation_history_get_update(pass, output_history);
  if (update == NULL) {
    return false;
  }
  update->result = true;
  update->result_key = *key;
  update->result_sdr_tf = sdr_tf;
  update->result_linear = linear;
  return true;
}

static void animation_history_commit_updates(struct fx_gles_render_pass* pass, bool success) {
  struct fx_animation_history_update *update, *tmp;
  wl_list_for_each_safe(update, tmp, &pass->animation_history_updates, link) {
    if (success && update->result) {
      update->history->result_key = update->result_key;
      update->history->result_sdr_tf = update->result_sdr_tf;
      update->history->result_linear = update->result_linear;
      update->history->result_valid = true;
    } else if (success) {
      update->history->previous = update->previous;
      update->history->valid = true;
    }
    wl_list_remove(&update->link);
    free(update);
  }
}

struct fx_framebuffer* fx_render_pass_blur_saved_pixels_buffer(struct fx_gles_render_pass* pass) {
  if (pass->fx_offscreen_buffers == NULL) {
    return NULL;
  }
  if (pass->blur_saved_pixels_buffer == NULL) {
    pass->blur_saved_pixels_buffer =
        acquire_scratch_buffer(pass, false, pass->buffer->buffer->width, pass->buffer->buffer->height);
  }
  return pass->blur_saved_pixels_buffer;
}

///
/// Base Wlroots pass functions
///

static const struct wlr_render_pass_impl render_pass_impl;

static uint64_t render(const struct wlr_box* box, const pixman_region32_t* clip, GLint attrib);
static void
render_pass_mark_updated(struct fx_gles_render_pass* pass, const struct wlr_box* box, const pixman_region32_t* clip);
static void set_proj_matrix(GLint loc, const float proj[9], const struct wlr_box* box);
static void set_tex_matrix(GLint loc, enum wl_output_transform trans, const struct wlr_fbox* box);

struct fx_gles_render_pass* fx_get_render_pass(struct wlr_render_pass* render_pass) {
  assert(render_pass->impl == &render_pass_impl);
  struct fx_gles_render_pass* pass = wl_container_of(render_pass, pass, base);
  return pass;
}

static bool render_pass_apply_output_transform(struct fx_gles_render_pass* pass) {
  if (pass->buffer == pass->output_buffer || !pixman_region32_not_empty(&pass->updated_region)) {
    return true;
  }

  struct fx_renderer* renderer = pass->buffer->renderer;
  struct wlr_texture* wlr_texture = fx_texture_from_buffer(&renderer->wlr_renderer, pass->buffer->buffer);
  if (wlr_texture == NULL) {
    return false;
  }
  struct fx_texture* texture = fx_get_texture(wlr_texture);
  struct output_shader* shader = &renderer->shaders.output;
  struct wlr_box box = {
      .width = pass->output_buffer->buffer->width,
      .height = pass->output_buffer->buffer->height,
  };
  struct wlr_fbox src_box = {
      .width = 1.0,
      .height = 1.0,
  };

  fx_framebuffer_bind(pass->output_buffer);
  glViewport(0, 0, box.width, box.height);
  glDisable(GL_BLEND);
  glDisable(GL_STENCIL_TEST);
  glUseProgram(shader->program);

  glActiveTexture(GL_TEXTURE0);
  glBindTexture(texture->target, texture->tex);
  glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glUniform1i(shader->tex, 0);

  glUniform1i(shader->copy_encoded_sdr, pass->offscreen_composition);
  if (!pass->offscreen_composition) {
    glUniformMatrix3fv(shader->matrix, 1, GL_FALSE, pass->output_matrix);
    glUniform1i(shader->inverse_eotf, pass->output_tf);
    glUniform1i(shader->has_lut, pass->output_lut != 0);
    glUniform1f(shader->lut_dim, pass->output_lut_dim);
    glUniform1f(shader->icc_lut_dim, pass->output_icc_lut_dim);
    if (pass->output_icc_lut != 0) {
      glActiveTexture(GL_TEXTURE2);
      glBindTexture(GL_TEXTURE_2D, pass->output_icc_lut);
      glUniform1i(shader->icc_lut, 2);
    }
    if (pass->output_lut != 0) {
      glActiveTexture(GL_TEXTURE1);
      glBindTexture(GL_TEXTURE_2D, pass->output_lut);
      glUniform1i(shader->lut, 1);
    }
  }

  set_proj_matrix(shader->proj, pass->projection_matrix, &box);
  set_tex_matrix(shader->tex_proj, WL_OUTPUT_TRANSFORM_NORMAL, &src_box);
  render(&box, &pass->updated_region, shader->pos_attrib);

  glActiveTexture(GL_TEXTURE2);
  glBindTexture(GL_TEXTURE_2D, 0);
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, 0);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(texture->target, 0);
  wlr_texture_destroy(wlr_texture);
  return true;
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
  if (!render_pass_apply_output_transform(pass)) {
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
  animation_history_commit_updates(pass, ok);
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

///
/// FX pass functions
///

// Initialize the stenciling work. Returns false when the pass target has no
// stencil buffer, in which case no mask is active and stencil_mask_close and
// stencil_mask_fini must be skipped.
//
// Only the rectangles of `area` are cleared: the masked draw tests the
// stencil nowhere else, and every mask clears the pixels it tests before it
// writes, so values another mask left outside them are never read.
static bool stencil_mask_init(struct fx_gles_render_pass* pass, const pixman_region32_t* area) {
  if (!fx_framebuffer_ensure_stencil(pass->buffer)) {
    return false;
  }
  const int width = pass->buffer->buffer->width;
  const int height = pass->buffer->buffer->height;
  int count = 0;
  const pixman_box32_t* rects = pixman_region32_rectangles(area, &count);
  glEnable(GL_SCISSOR_TEST);
  glClearStencil(0);
  for (int i = 0; i < count; i++) {
    const int x1 = rects[i].x1 > 0 ? rects[i].x1 : 0;
    const int y1 = rects[i].y1 > 0 ? rects[i].y1 : 0;
    const int x2 = rects[i].x2 < width ? rects[i].x2 : width;
    const int y2 = rects[i].y2 < height ? rects[i].y2 : height;
    if (x2 > x1 && y2 > y1) {
      // The pass projects with FLIPPED_180, so GL row y is target row y.
      glScissor(x1, y1, x2 - x1, y2 - y1);
      glClear(GL_STENCIL_BUFFER_BIT);
    }
  }
  glDisable(GL_SCISSOR_TEST);
  glEnable(GL_STENCIL_TEST);

  glStencilFunc(GL_ALWAYS, 1, 0xFF);
  glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
  // Disable writing to color buffer
  glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
  return true;
}

// Close the mask
static void stencil_mask_close(bool draw_inside_mask) {
  // Reenable writing to color buffer
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  if (draw_inside_mask) {
    glStencilFunc(GL_EQUAL, 1, 0xFF);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    return;
  }
  glStencilFunc(GL_NOTEQUAL, 1, 0xFF);
  glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
}

// Finish stenciling. The next mask clears the pixels it tests itself.
static void stencil_mask_fini(void) { glDisable(GL_STENCIL_TEST); }

// Returns the number of pixels drawn.
static uint64_t render(const struct wlr_box* box, const pixman_region32_t* clip, GLint attrib) {
  pixman_region32_t region;
  pixman_region32_init_rect(&region, box->x, box->y, box->width, box->height);

  if (clip) {
    pixman_region32_intersect(&region, &region, clip);
  }

  int rects_len;
  const pixman_box32_t* rects = pixman_region32_rectangles(&region, &rects_len);
  if (rects_len == 0) {
    pixman_region32_fini(&region);
    return 0;
  }

  uint64_t area = 0;
  glEnableVertexAttribArray(attrib);

  for (int i = 0; i < rects_len;) {
    int batch = rects_len - i < MAX_QUADS ? rects_len - i : MAX_QUADS;
    int batch_end = batch + i;

    size_t vert_index = 0;
    GLfloat verts[MAX_QUADS * 6 * 2];
    for (; i < batch_end; i++) {
      const pixman_box32_t* rect = &rects[i];
      area += (uint64_t)(rect->x2 - rect->x1) * (uint64_t)(rect->y2 - rect->y1);

      verts[vert_index++] = (GLfloat)(rect->x1 - box->x) / box->width;
      verts[vert_index++] = (GLfloat)(rect->y1 - box->y) / box->height;
      verts[vert_index++] = (GLfloat)(rect->x2 - box->x) / box->width;
      verts[vert_index++] = (GLfloat)(rect->y1 - box->y) / box->height;
      verts[vert_index++] = (GLfloat)(rect->x1 - box->x) / box->width;
      verts[vert_index++] = (GLfloat)(rect->y2 - box->y) / box->height;
      verts[vert_index++] = (GLfloat)(rect->x2 - box->x) / box->width;
      verts[vert_index++] = (GLfloat)(rect->y1 - box->y) / box->height;
      verts[vert_index++] = (GLfloat)(rect->x2 - box->x) / box->width;
      verts[vert_index++] = (GLfloat)(rect->y2 - box->y) / box->height;
      verts[vert_index++] = (GLfloat)(rect->x1 - box->x) / box->width;
      verts[vert_index++] = (GLfloat)(rect->y2 - box->y) / box->height;
    }

    glVertexAttribPointer(attrib, 2, GL_FLOAT, GL_FALSE, 0, verts);
    glDrawArrays(GL_TRIANGLES, 0, batch * 6);
  }

  glDisableVertexAttribArray(attrib);

  pixman_region32_fini(&region);
  return area;
}

static void set_proj_matrix(GLint loc, const float proj[9], const struct wlr_box* box) {
  float gl_matrix[9];
  wlr_matrix_identity(gl_matrix);
  wlr_matrix_translate(gl_matrix, box->x, box->y);
  wlr_matrix_scale(gl_matrix, box->width, box->height);
  wlr_matrix_multiply(gl_matrix, proj, gl_matrix);
  glUniformMatrix3fv(loc, 1, GL_FALSE, gl_matrix);
}

static void make_tex_matrix(float tex_matrix[9], enum wl_output_transform trans, const struct wlr_fbox* box) {
  wlr_matrix_identity(tex_matrix);
  wlr_matrix_translate(tex_matrix, box->x, box->y);
  wlr_matrix_scale(tex_matrix, box->width, box->height);
  wlr_matrix_translate(tex_matrix, .5, .5);

  // since textures have a different origin point we have to transform
  // differently if we are rotating
  if (trans & WL_OUTPUT_TRANSFORM_90) {
    wlr_matrix_transform(tex_matrix, wlr_output_transform_invert(trans));
  } else {
    wlr_matrix_transform(tex_matrix, trans);
  }
  wlr_matrix_translate(tex_matrix, -.5, -.5);
}

static void set_tex_matrix(GLint loc, enum wl_output_transform trans, const struct wlr_fbox* box) {
  float tex_matrix[9];
  make_tex_matrix(tex_matrix, trans, box);
  glUniformMatrix3fv(loc, 1, GL_FALSE, tex_matrix);
}

static void
bind_region_mask(const struct fx_render_texture_options* options, GLint enabled, GLint sampler, GLint matrix) {
  glUniform1i(enabled, options->region_mask != NULL);
  glUniform1i(sampler, 3);
  if (options->region_mask == NULL) {
    return;
  }
  struct fx_texture* texture = fx_get_texture(options->region_mask);
  glActiveTexture(GL_TEXTURE3);
  glBindTexture(texture->target, texture->tex);
  glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  const struct wlr_fbox* box = &options->region_mask_box;
  float transform[9];
  make_tex_matrix(transform, options->region_mask_transform, &(struct wlr_fbox){.width = 1, .height = 1});
  wlr_matrix_scale(transform, 1.0 / box->width, 1.0 / box->height);
  wlr_matrix_translate(transform, -box->x, -box->y);
  glUniformMatrix3fv(matrix, 1, GL_FALSE, transform);
  glActiveTexture(GL_TEXTURE0);
}

static void unbind_region_mask(const struct fx_render_texture_options* options) {
  if (options->region_mask == NULL) {
    return;
  }
  glActiveTexture(GL_TEXTURE3);
  glBindTexture(GL_TEXTURE_2D, 0);
  glActiveTexture(GL_TEXTURE0);
}

static bool push_capture(struct fx_gles_render_pass* pass, const struct wlr_box* box, bool group) {
  if (pass->fx_offscreen_buffers == NULL
      || pass->animation_depth == FX_ANIMATION_DEPTH
      || (group && pass->group_depth != 0)
      || pass->buffer->renderer->fail_animation_capture_for_test
      || box->width <= 0
      || box->height <= 0) {
    pass->animation_failed = true;
    return false;
  }
  const int width = box->width, height = box->height;
  struct fx_framebuffer* target = acquire_scratch_buffer(pass, true, width, height);
  if (target == NULL) {
    return false;
  }
  struct wlr_texture* texture = fx_texture_from_buffer(&target->renderer->wlr_renderer, target->buffer);
  if (texture == NULL || fx_get_texture(texture)->target != GL_TEXTURE_2D) {
    if (texture != NULL) {
      wlr_texture_destroy(texture);
    }
    fx_scratch_release(pass->fx_offscreen_buffers, target);
    fx_framebuffer_bind(pass->buffer);
    pass->animation_failed = true;
    wlr_log(WLR_ERROR, "Cannot sample animation target; using normal presentation");
    return false;
  }
  pass->animation_buffers[pass->animation_depth] = target;
  pass->animation_textures[pass->animation_depth] = texture;
  pass->animation_parents[pass->animation_depth] = pass->buffer;
  pass->animation_suppress[pass->animation_depth] = pass->suppress_updated;
  pass->animation_has_draws[pass->animation_depth] = false;
  pass->animation_boxes[pass->animation_depth] = *box;
  pass->animation_depth++;
  if (group) {
    pass->group_depth = pass->animation_depth;
  }
  pass->buffer = target;
  pass->suppress_updated = true;
  fx_framebuffer_bind(target);
  matrix_projection(pass->projection_matrix, width, height, WL_OUTPUT_TRANSFORM_FLIPPED_180);
  glViewport(0, 0, width, height);
  glDisable(GL_SCISSOR_TEST);
  glClearColor(0, 0, 0, 0);
  glClear(GL_COLOR_BUFFER_BIT);
  return true;
}

bool fx_render_pass_begin_capture(struct fx_gles_render_pass* pass, const struct wlr_box* box) {
  return push_capture(pass, box, true);
}

bool fx_render_pass_begin_animation(struct fx_gles_render_pass* pass) {
  const struct wlr_box box = {.width = pass->buffer->buffer->width, .height = pass->buffer->buffer->height};
  return push_capture(pass, &box, false);
}

bool fx_render_pass_begin_animation_box(struct fx_gles_render_pass* pass, const struct wlr_box* box) {
  return push_capture(pass, box, false);
}

bool fx_render_pass_begin_isolation(struct fx_gles_render_pass* pass) {
  if (pass->isolation_depth != 0 || !fx_render_pass_begin_animation(pass)) {
    pass->animation_failed = true;
    return false;
  }
  pass->isolation_depth = pass->animation_depth;
  return true;
}

// Buffer pixels per logical pixel. Summing both sides keeps the ratio when a
// 90 or 270 degree output swaps the buffer box's width and height.
static float animation_box_scale(const struct wlr_box* box, const struct wlr_box* logical_box) {
  const int buffer = box->width + box->height;
  const int logical = logical_box->width + logical_box->height;
  return buffer > 0 && logical > 0 ? (float)buffer / logical : 1.0F;
}

// Grows the node boxes by `expand` logical pixels on every side. The buffer box
// scales by the box's own scale so a fractional output keeps whole pixels.
static void expand_animation_boxes(struct wlr_box* box, struct wlr_box* logical_box, int expand) {
  if (expand <= 0) {
    return;
  }
  const float scale = animation_box_scale(box, logical_box);
  const int buffer_expand = (int)ceilf(expand * scale);
  box->x -= buffer_expand;
  box->y -= buffer_expand;
  box->width += 2 * buffer_expand;
  box->height += 2 * buffer_expand;
  logical_box->x -= expand;
  logical_box->y -= expand;
  logical_box->width += 2 * expand;
  logical_box->height += 2 * expand;
}

struct wlr_box fx_effect_composite_drawn_box(const struct wlr_box* box, const struct wlr_box* logical_box, int expand) {
  struct wlr_box drawn = *box;
  struct wlr_box logical = *logical_box;
  expand_animation_boxes(&drawn, &logical, expand);
  return drawn;
}

static void draw_animation_texture(
    struct fx_gles_render_pass* pass, struct wlr_texture* wlr_texture, struct fx_effect_shader* shader,
    const struct fx_animation_parameters* parameters, const struct wlr_box* box, const struct wlr_box* source_box,
    const struct wlr_box* logical_box, int expand, const struct fx_effect_geometry* geometry,
    const float* corner_radius, const float* pointer, const struct fx_cursor_path* pointer_path, const float* audio,
    enum wl_output_transform transform, const pixman_region32_t* clip, struct wlr_texture* previous_texture,
    const struct wlr_box* previous_source_box, const float projection[9], bool blend, bool mark_updated,
    struct wlr_texture* blurred_texture, const struct fx_effect_composite* material
) {
  TRACY_BOTH_ZONES_START(pass->buffer->renderer);
  struct fx_texture* texture = fx_get_texture(wlr_texture);
  glUseProgram(shader->program);
  fx_effect_shader_bind_parameters(shader, parameters);
  static const float silent_audio[FX_AUDIO_VALUES] = {0};
  const float* audio_input = audio != NULL ? audio : silent_audio;
  if (shader->audio_tex >= 0) {
    struct fx_offscreen_buffers* output = pass->fx_offscreen_buffers;
    if (output == NULL) {
      pass->animation_failed = true;
      TRACY_BOTH_ZONES_END;
      return;
    }
    uint8_t bands[FX_AUDIO_BANDS];
    for (unsigned i = 0; i < FX_AUDIO_BANDS; i++) {
      bands[i] = (uint8_t)lroundf(fminf(1.0F, fmaxf(0.0F, audio_input[i])) * 255.0F);
    }
    glActiveTexture(GL_TEXTURE3);
    if (output->audio_texture == 0) {
      glGenTextures(1, &output->audio_texture);
      glBindTexture(GL_TEXTURE_2D, output->audio_texture);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, FX_AUDIO_BANDS, 1, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, bands);
    } else {
      glBindTexture(GL_TEXTURE_2D, output->audio_texture);
      if (memcmp(output->audio_bands, bands, sizeof(bands)) != 0) {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, FX_AUDIO_BANDS, 1, GL_LUMINANCE, GL_UNSIGNED_BYTE, bands);
      }
    }
    memcpy(output->audio_bands, bands, sizeof(bands));
    glUniform1i(shader->audio_tex, 3);
  }
  fx_effect_shader_bind_uniform_data(
      shader, "umbriel_audio_ready", FX_UNIFORM_FLOAT, 1, &audio_input[FX_AUDIO_BANDS], sizeof(*audio_input)
  );
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, texture->tex);
  const GLint filter =
      pass->has_color_transform && !pass->buffer->renderer->exts.half_float_linear ? GL_NEAREST : GL_LINEAR;
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
  glUniform1i(shader->tex, 0);
  if (shader->incoming_tex >= 0) {
    struct wlr_texture* incoming = pass->workspace_incoming != NULL ? pass->workspace_incoming : wlr_texture;
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, fx_get_texture(incoming)->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glUniform1i(shader->incoming_tex, 2);
    glActiveTexture(GL_TEXTURE0);
  }
  glUniform1f(shader->progress, parameters->progress);
  glUniform1f(shader->linear_progress, parameters->linear_progress);
  glUniform1f(shader->direction, parameters->direction);
  const float effect_scale = parameters->scale > 0.0F ? parameters->scale : 1.0F;
  glUniform2f(shader->size, logical_box->width / effect_scale, logical_box->height / effect_scale);
  glUniform2f(
      shader->expand, logical_box->width > 0 ? (float)expand / logical_box->width : 0.0F,
      logical_box->height > 0 ? (float)expand / logical_box->height : 0.0F
  );
  // Uniforms persist on a shared program, so a draw without geometry binds no hole.
  if (shader->kind == FX_EFFECT_BORDER) {
    static const struct fx_effect_geometry no_hole = {0};
    const struct fx_effect_geometry* border = geometry != NULL ? geometry : &no_hole;
    int width = box->width, height = box->height;
    wlr_output_transform_coords(transform, &width, &height);
    struct fx_uniform hole = {.name = "umbriel_border_hole", .type = FX_UNIFORM_VEC4, .count = 1};
    hole.floats[0] = width > 0 ? (float)border->hole.x / width : 0;
    hole.floats[1] = height > 0 ? (float)border->hole.y / height : 0;
    hole.floats[2] = width > 0 ? (float)border->hole.width / width : 0;
    hole.floats[3] = height > 0 ? (float)border->hole.height / height : 0;
    fx_effect_shader_bind_uniform(shader, &hole);
    struct fx_uniform radius = {.name = "umbriel_border_radius", .type = FX_UNIFORM_VEC4, .count = 1};
    for (unsigned i = 0; i < 4; i++) {
      radius.floats[i] = border->radius[i] / (animation_box_scale(box, logical_box) * effect_scale);
    }
    fx_effect_shader_bind_uniform(shader, &radius);
  }
  if (shader->kind == FX_EFFECT_WINDOW || shader->kind == FX_EFFECT_BACKDROP || shader->kind == FX_EFFECT_CURSOR) {
    struct fx_uniform corners = {.name = "umbriel_corner_radius", .type = FX_UNIFORM_VEC4, .count = 1};
    if (corner_radius != NULL) {
      for (unsigned i = 0; i < 4; i++) {
        corners.floats[i] = corner_radius[i] / effect_scale;
      }
    }
    fx_effect_shader_bind_uniform(shader, &corners);
  }
  if (shader->kind == FX_EFFECT_BORDER || shader->kind == FX_EFFECT_WINDOW || shader->kind == FX_EFFECT_CURSOR) {
    struct fx_uniform shape = {
        .name = "umbriel_corner_shape",
        .type = FX_UNIFORM_INT,
        .count = 1,
        .ints = {(int)pass->buffer->renderer->corner_shape}
    };
    fx_effect_shader_bind_uniform(shader, &shape);
  }
  if (shader->kind == FX_EFFECT_CURSOR) {
    struct fx_uniform at = {.name = "umbriel_pointer", .type = FX_UNIFORM_VEC2, .count = 1};
    if (pointer != NULL) {
      memcpy(at.floats, pointer, 2 * sizeof(*pointer));
    }
    fx_effect_shader_bind_uniform(shader, &at);
    if (pointer_path != NULL && pointer_path->count > 0) {
      fx_effect_shader_bind_uniform_data(
          shader, "umbriel_pointer_path", FX_UNIFORM_VEC4, pointer_path->count, pointer_path->points,
          sizeof(pointer_path->points)
      );
    }
  }
  glUniform1f(shader->scale, animation_box_scale(box, logical_box) * effect_scale);
  glUniform4fv(shader->random_seed, 1, parameters->random_seed);
  const struct wlr_fbox unit = {.width = 1, .height = 1};
  float uv_matrix[9], inverse[9], sample_matrix[9];
  make_tex_matrix(uv_matrix, transform, &unit);
  matrix_invert(inverse, uv_matrix);
  wlr_matrix_identity(sample_matrix);
  wlr_matrix_translate(
      sample_matrix, (float)source_box->x / wlr_texture->width, (float)source_box->y / wlr_texture->height
  );
  wlr_matrix_scale(
      sample_matrix, (float)source_box->width / wlr_texture->width, (float)source_box->height / wlr_texture->height
  );
  wlr_matrix_multiply(sample_matrix, sample_matrix, inverse);
  glUniformMatrix3fv(shader->tex_proj, 1, GL_FALSE, uv_matrix);
  glUniformMatrix3fv(shader->sample_matrix, 1, GL_FALSE, sample_matrix);
  if (shader->kind == FX_EFFECT_WINDOW || shader->kind == FX_EFFECT_BACKDROP) {
    struct wlr_texture* raw = material != NULL && material->raw_texture != NULL ? material->raw_texture : wlr_texture;
    glUniform1i(shader->apply_mask, material == NULL || !material->mask_disabled);
    glActiveTexture(GL_TEXTURE5);
    glBindTexture(GL_TEXTURE_2D, fx_get_texture(raw)->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glUniform1i(shader->raw_tex, 5);
    wlr_matrix_identity(sample_matrix);
    wlr_matrix_translate(sample_matrix, (float)source_box->x / raw->width, (float)source_box->y / raw->height);
    wlr_matrix_scale(sample_matrix, (float)source_box->width / raw->width, (float)source_box->height / raw->height);
    wlr_matrix_multiply(sample_matrix, sample_matrix, inverse);
    glUniformMatrix3fv(shader->raw_sample_matrix, 1, GL_FALSE, sample_matrix);
    // Restrict new helpers to the declared sampling halo, clipped at the actual
    // scene boundary. Existing umbriel_sample retains its surface-local contract.
    const float padding = shader->backdrop_padding * animation_box_scale(box, logical_box);
    float left = fmaxf(0.5F, source_box->x - padding + 0.5F);
    float top = fmaxf(0.5F, source_box->y - padding + 0.5F);
    float right = fminf(raw->width - 0.5F, source_box->x + source_box->width + padding - 0.5F);
    float bottom = fminf(raw->height - 0.5F, source_box->y + source_box->height + padding - 0.5F);
    glUniform4f(
        shader->backdrop_bounds, left / raw->width, top / raw->height, right / raw->width, bottom / raw->height
    );
    struct wlr_texture* blurred = blurred_texture != NULL ? blurred_texture : raw;
    const float divisor = blurred_texture != NULL ? 2.0F : 1.0F;
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D, fx_get_texture(blurred)->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glUniform1i(shader->blurred_tex, 4);
    wlr_matrix_identity(sample_matrix);
    wlr_matrix_translate(
        sample_matrix, source_box->x / (divisor * blurred->width), source_box->y / (divisor * blurred->height)
    );
    wlr_matrix_scale(
        sample_matrix, source_box->width / (divisor * blurred->width), source_box->height / (divisor * blurred->height)
    );
    wlr_matrix_multiply(sample_matrix, sample_matrix, inverse);
    glUniformMatrix3fv(shader->blurred_sample_matrix, 1, GL_FALSE, sample_matrix);
    glUniform4f(
        shader->blurred_bounds, fmaxf(0.5F, left / divisor) / blurred->width,
        fmaxf(0.5F, top / divisor) / blurred->height, fminf(blurred->width - 0.5F, right / divisor) / blurred->width,
        fminf(blurred->height - 0.5F, bottom / divisor) / blurred->height
    );
    glActiveTexture(GL_TEXTURE0);
  }
  if (shader->previous_tex >= 0) {
    if (previous_texture == NULL || previous_source_box == NULL) {
      previous_texture = wlr_texture;
      previous_source_box = source_box;
    }
    struct fx_texture* previous = fx_get_texture(previous_texture);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, previous->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glUniform1i(shader->previous_tex, 1);
    wlr_matrix_identity(sample_matrix);
    wlr_matrix_translate(
        sample_matrix, (float)previous_source_box->x / previous_texture->width,
        (float)previous_source_box->y / previous_texture->height
    );
    wlr_matrix_scale(
        sample_matrix, (float)previous_source_box->width / previous_texture->width,
        (float)previous_source_box->height / previous_texture->height
    );
    wlr_matrix_multiply(sample_matrix, sample_matrix, inverse);
    glUniformMatrix3fv(shader->previous_sample_matrix, 1, GL_FALSE, sample_matrix);
    glActiveTexture(GL_TEXTURE0);
  }
  set_proj_matrix(shader->proj, projection, box);
  if (blend) {
    glEnable(GL_BLEND);
  } else {
    glDisable(GL_BLEND);
  }
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glDisable(GL_STENCIL_TEST);
  if (mark_updated) {
    render_pass_mark_updated(pass, box, clip);
  }
  render(box, clip, shader->position);
  if (shader->audio_tex >= 0) {
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
  }
  if (shader->incoming_tex >= 0) {
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
  }
  glBindTexture(GL_TEXTURE_2D, 0);
  if (shader->previous_tex >= 0) {
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
  }
  TRACY_BOTH_ZONES_END;
}

static struct wlr_texture* pop_animation_capture_fb(struct fx_gles_render_pass* pass, struct fx_framebuffer** out_fb) {
  assert(pass->animation_depth > 0);
  pass->animation_depth--;
  if (pass->animation_depth < pass->group_depth) {
    pass->group_depth = 0;
  }
  struct fx_framebuffer* fb = pass->animation_buffers[pass->animation_depth];
  pass->animation_buffers[pass->animation_depth] = NULL;
  if (out_fb != NULL) {
    *out_fb = fb;
  } else {
    fx_scratch_release(pass->fx_offscreen_buffers, fb);
  }
  pass->buffer = pass->animation_parents[pass->animation_depth];
  pass->suppress_updated = pass->animation_suppress[pass->animation_depth];
  fx_framebuffer_bind(pass->buffer);
  const int width = pass->buffer->buffer->width, height = pass->buffer->buffer->height;
  matrix_projection(pass->projection_matrix, width, height, WL_OUTPUT_TRANSFORM_FLIPPED_180);
  glViewport(0, 0, width, height);
  return pass->animation_textures[pass->animation_depth];
}

static struct wlr_texture* pop_animation_capture(struct fx_gles_render_pass* pass) {
  return pop_animation_capture_fb(pass, NULL);
}

void fx_render_pass_cancel_isolation(struct fx_gles_render_pass* pass) {
  assert(pass->isolation_depth == pass->animation_depth);
  wlr_texture_destroy(pop_animation_capture(pass));
  pass->isolation_depth = 0;
  pass->isolation_content = false;
}

void fx_render_pass_end_capture(
    struct fx_gles_render_pass* pass, const struct wlr_box* box, const pixman_region32_t* clip
) {
  struct wlr_texture* texture = pop_animation_capture(pass);
  const struct fx_render_texture_options options = {
      .base = {
          .texture = texture,
          .dst_box = *box,
          .clip = clip,
          .filter_mode = WLR_SCALE_FILTER_NEAREST,
          .blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
          .transfer_function = pass->has_color_transform ? WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR : 0,
      },
  };
  fx_render_pass_add_texture(pass, &options);
  wlr_texture_destroy(texture);
}

static bool ensure_light_program(struct fx_renderer* renderer) {
  if (renderer->effect_light_attempted) {
    return renderer->effect_light_program != 0;
  }
  renderer->effect_light_attempted = true;
  renderer->effect_light_program = link_program(effect_light_frag_src);
  if (renderer->effect_light_program == 0) {
    return false;
  }
  GLuint p = renderer->effect_light_program;
  renderer->effect_light_proj = glGetUniformLocation(p, "proj");
  renderer->effect_light_tex_proj = glGetUniformLocation(p, "tex_proj");
  renderer->effect_light_pos = glGetAttribLocation(p, "pos");
  renderer->effect_light_tex = glGetUniformLocation(p, "tex");
  renderer->effect_light_gain = glGetUniformLocation(p, "gain");
  renderer->effect_light_linear = glGetUniformLocation(p, "linear");
  renderer->effect_light_emission = glGetUniformLocation(p, "emission");
  renderer->effect_light_source_linear = glGetUniformLocation(p, "source_linear");
  renderer->effect_light_threshold = glGetUniformLocation(p, "threshold");
  renderer->effect_light_source_region = glGetUniformLocation(p, "source_region");
  return true;
}

// A half float target that is not renderable is retried as RGBA8, and `type`
// stays RGBA8 for the targets after it.
static bool light_target_init(GLuint* texture, GLuint* framebuffer, int width, int height, GLenum* type) {
  while (true) {
    glGenTextures(1, texture);
    glBindTexture(GL_TEXTURE_2D, *texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, *type, NULL);
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffers(1, framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, *framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *texture, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
      return true;
    }
    if (*type != GL_HALF_FLOAT_OES) {
      return false;
    }
    glDeleteFramebuffers(1, framebuffer);
    glDeleteTextures(1, texture);
    *framebuffer = *texture = 0;
    *type = GL_UNSIGNED_BYTE;
  }
}

static void light_cache_forget(struct fx_effect_light_cache* cache) {
  memset(cache->framebuffers, 0, sizeof(cache->framebuffers));
  memset(cache->textures, 0, sizeof(cache->textures));
  cache->emission_framebuffer = cache->emission_texture = 0;
  cache->emission_width = cache->emission_height = 0;
  cache->valid = false;
  cache->failed = false;
}

static void light_cache_release(struct fx_effect_light_cache* cache) {
  glDeleteFramebuffers(1, &cache->emission_framebuffer);
  glDeleteTextures(1, &cache->emission_texture);
  glDeleteFramebuffers(FX_LIGHT_LEVELS + 1, cache->framebuffers);
  glDeleteTextures(FX_LIGHT_LEVELS + 1, cache->textures);
  light_cache_forget(cache);
}

// Releases the GL objects in the renderer's context and stops tracking the renderer.
static void light_cache_detach(struct fx_effect_light_cache* cache) {
  struct wlr_egl_context previous;
  if (wlr_egl_make_current(cache->renderer->egl, &previous)) {
    light_cache_release(cache);
    wlr_egl_restore_context(&previous);
  } else {
    light_cache_forget(cache);
  }
  wl_list_remove(&cache->renderer_destroy.link);
  cache->renderer = NULL;
}

// The renderer's context is still alive while its destroy signal runs.
static void light_cache_renderer_destroy(struct wl_listener* listener, void* data) {
  struct fx_effect_light_cache* cache = wl_container_of(listener, cache, renderer_destroy);
  light_cache_detach(cache);
}

struct fx_effect_light_cache* fx_effect_light_cache_create(struct fx_renderer* renderer) {
  struct fx_effect_light_cache* cache = calloc(1, sizeof(*cache));
  if (cache == NULL) {
    return NULL;
  }
  cache->renderer = renderer;
  cache->renderer_destroy.notify = light_cache_renderer_destroy;
  wl_signal_add(&renderer->wlr_renderer.events.destroy, &cache->renderer_destroy);
  return cache;
}

void fx_effect_light_cache_destroy(struct fx_effect_light_cache* cache) {
  if (cache == NULL) {
    return;
  }
  if (cache->renderer != NULL) {
    light_cache_detach(cache);
  }
  free(cache);
}

// Allocates (or reuses) the emission texture and pyramid for a drawn box of
// `width` x `height` buffer pixels with `margin` around it. Half float when the
// renderer can filter it, so screen-blended light does not band. A failed
// allocation is not retried until the size changes.
static bool
light_cache_prepare(struct fx_effect_light_cache* cache, int width, int height, int margin, float spread_px) {
  const int full_width = width + 2 * margin;
  const int full_height = height + 2 * margin;
  const float radius = spread_px * 0.5F;
  int levels = (int)ceilf(log2f(radius / 3 + 1));
  levels = levels < 1 ? 1 : (levels > FX_LIGHT_LEVELS ? FX_LIGHT_LEVELS : levels);
  if (cache->emission_width == width
      && cache->emission_height == height
      && cache->margin == margin
      && cache->levels == levels) {
    return !cache->failed;
  }
  light_cache_release(cache);
  cache->emission_width = width;
  cache->emission_height = height;
  cache->margin = margin;
  cache->levels = levels;
  GLenum type = cache->renderer->exts.OES_texture_half_float_linear ? GL_HALF_FLOAT_OES : GL_UNSIGNED_BYTE;
  bool ok = light_target_init(&cache->emission_texture, &cache->emission_framebuffer, width, height, &type);
  const int w = (full_width + 1) / 2, h = (full_height + 1) / 2;
  for (int i = 0; ok && i <= levels; i++) {
    cache->widths[i] = (w + (1 << i) - 1) >> i;
    cache->heights[i] = (h + (1 << i) - 1) >> i;
    if (cache->widths[i] < 1) {
      cache->widths[i] = 1;
    }
    if (cache->heights[i] < 1) {
      cache->heights[i] = 1;
    }
    ok = light_target_init(&cache->textures[i], &cache->framebuffers[i], cache->widths[i], cache->heights[i], &type);
  }
  cache->failed = !ok;
  if (!ok) {
    wlr_log(WLR_ERROR, "Cannot allocate effect light buffers; keeping the plain border");
  }
  return ok;
}

static void light_blur(
    struct fx_effect_light_cache* cache, int source, int target, struct blur_shader* shader, float offset, bool down
) {
  glBindFramebuffer(GL_FRAMEBUFFER, cache->framebuffers[target]);
  glViewport(0, 0, cache->widths[target], cache->heights[target]);
  glUseProgram(shader->program);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, cache->textures[source]);
  glUniform1i(shader->tex, 0);
  glUniform1f(shader->radius, offset);
  const float ws = cache->widths[source], hs = cache->heights[source];
  glUniform2f(shader->halfpixel, 0.5F / ws, 0.5F / hs);
  glUniform4f(shader->sample_bounds, 0.5F / ws, 0.5F / hs, 1 - 0.5F / ws, 1 - 0.5F / hs);
  float projection[9];
  matrix_projection(projection, cache->widths[target], cache->heights[target], WL_OUTPUT_TRANSFORM_FLIPPED_180);
  const struct wlr_box box = {.width = cache->widths[target], .height = cache->heights[target]};
  set_proj_matrix(shader->proj, projection, &box);
  // The Kawase shaders expect the level ratio in the UV scale.
  const struct wlr_fbox uv = {.width = down ? 0.5 : 2, .height = down ? 0.5 : 2};
  set_tex_matrix(shader->tex_proj, WL_OUTPUT_TRANSFORM_NORMAL, &uv);
  render(&box, NULL, shader->pos_attrib);
}

// The pass sdr_tf when the pass works in linear light, or 0 (no transfer
// function) when its target holds encoded values.
static enum wlr_color_transfer_function linear_sdr_tf(const struct fx_gles_render_pass* pass) {
  return pass->has_color_transform ? pass->sdr_tf : 0;
}

// Renders the slot's program a second time into the emission texture, then
// thresholds it into level 0 and blurs the pyramid. Restores the pass target.
static void emit_light(
    struct fx_gles_render_pass* pass, const struct fx_effect_composite* composite, struct wlr_texture* texture,
    const struct wlr_box* source_box, struct wlr_texture* previous_texture, const struct wlr_box* previous_box,
    const struct wlr_box* box, const struct wlr_box* logical_box, const struct fx_effect_geometry* geometry
) {
  struct fx_effect_light_cache* cache = composite->light;
  struct fx_renderer* renderer = pass->buffer->renderer;
  const struct fx_effect_light* light = &composite->parameters->light;
  if (cache->renderer != renderer || !ensure_light_program(renderer) || box->width <= 0 || box->height <= 0) {
    return;
  }
  const float scale = animation_box_scale(box, logical_box);
  const float spread_px = light->spread * scale;
  // The proxy's logical margin in buffer px, so the pyramid and the proxy cover one rectangle.
  const int margin = (int)ceilf(ceilf(light->spread * 2 + 8) * scale);
  if (!light_cache_prepare(cache, box->width, box->height, margin, spread_px)) {
    fx_framebuffer_bind(pass->buffer);
    return;
  }
  // 1. Program into the emission texture, unblended, no history write.
  glBindFramebuffer(GL_FRAMEBUFFER, cache->emission_framebuffer);
  glViewport(0, 0, box->width, box->height);
  glDisable(GL_SCISSOR_TEST);
  glClearColor(0, 0, 0, 0);
  glClear(GL_COLOR_BUFFER_BIT);
  float projection[9];
  matrix_projection(projection, box->width, box->height, WL_OUTPUT_TRANSFORM_FLIPPED_180);
  const struct wlr_box local = {.width = box->width, .height = box->height};
  draw_animation_texture(
      pass, texture, composite->shader, composite->parameters, &local, source_box, logical_box, composite->expand,
      geometry, composite->corner_radius, composite->pointer, composite->pointer_path, composite->audio,
      composite->transform, NULL, previous_texture, previous_box, projection, false, false, NULL, NULL
  );
  // 2. Threshold into level 0 (half resolution, margin around).
  glBindFramebuffer(GL_FRAMEBUFFER, cache->framebuffers[0]);
  glViewport(0, 0, cache->widths[0], cache->heights[0]);
  glClear(GL_COLOR_BUFFER_BIT);
  glUseProgram(renderer->effect_light_program);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, cache->emission_texture);
  glUniform1i(renderer->effect_light_tex, 0);
  glUniform1i(renderer->effect_light_emission, true);
  glUniform1i(renderer->effect_light_source_linear, linear_sdr_tf(pass));
  glUniform1f(renderer->effect_light_threshold, light->threshold);
  const float full_w = box->width + 2.0F * margin, full_h = box->height + 2.0F * margin;
  glUniform4f(
      renderer->effect_light_source_region, margin / full_w, margin / full_h, box->width / full_w, box->height / full_h
  );
  float level_projection[9];
  matrix_projection(level_projection, cache->widths[0], cache->heights[0], WL_OUTPUT_TRANSFORM_FLIPPED_180);
  const struct wlr_box level = {.width = cache->widths[0], .height = cache->heights[0]};
  set_proj_matrix(renderer->effect_light_proj, level_projection, &level);
  const struct wlr_fbox unit = {.width = 1, .height = 1};
  set_tex_matrix(renderer->effect_light_tex_proj, WL_OUTPUT_TRANSFORM_NORMAL, &unit);
  glDisable(GL_BLEND);
  render(&level, NULL, renderer->effect_light_pos);
  // 3. Kawase down then up.
  const float offset = (spread_px * 0.5F) / (3 * ((1 << cache->levels) - 1));
  for (int i = 1; i <= cache->levels; i++) {
    light_blur(cache, i - 1, i, &renderer->shaders.blur1, offset, true);
  }
  for (int i = cache->levels; i > 0; i--) {
    light_blur(cache, i, i - 1, &renderer->shaders.blur2, offset, false);
  }
  glBindTexture(GL_TEXTURE_2D, 0);
  cache->valid = true;
  glEnable(GL_BLEND);
  fx_framebuffer_bind(pass->buffer);
  glViewport(0, 0, pass->buffer->buffer->width, pass->buffer->buffer->height);
}

void fx_render_pass_add_effect_light(
    struct fx_gles_render_pass* pass, struct fx_effect_light_cache* cache, const struct fx_effect_light* light,
    const struct wlr_box* box, const pixman_region32_t* clip
) {
  struct fx_renderer* renderer = pass->buffer->renderer;
  if (cache == NULL || !cache->valid || cache->renderer != renderer || !ensure_light_program(renderer)) {
    return;
  }
  glUseProgram(renderer->effect_light_program);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, cache->textures[0]);
  glUniform1i(renderer->effect_light_tex, 0);
  glUniform1i(renderer->effect_light_emission, false);
  glUniform1f(renderer->effect_light_gain, light->intensity);
  glUniform1i(renderer->effect_light_linear, linear_sdr_tf(pass));
  set_proj_matrix(renderer->effect_light_proj, pass->projection_matrix, box);
  const struct wlr_fbox uv = {.width = 1, .height = 1};
  set_tex_matrix(renderer->effect_light_tex_proj, WL_OUTPUT_TRANSFORM_NORMAL, &uv);
  glEnable(GL_BLEND);
  glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_COLOR, GL_ZERO, GL_ONE);
  render_pass_mark_updated(pass, box, clip);
  render(box, clip, renderer->effect_light_pos);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glBindTexture(GL_TEXTURE_2D, 0);
}

// Draws `texture` through the composite's program over `composite->box`, the
// drawn box. `source_box` is the region of `texture` that maps onto it.
static bool effect_cache_key_equal(const struct fx_effect_cache_key* a, const struct fx_effect_cache_key* b) {
  return a->serial == b->serial
      && a->shader == b->shader
      && wlr_box_equal(&a->box, &b->box)
      && wlr_box_equal(&a->logical_box, &b->logical_box)
      && a->scale == b->scale
      && a->transform == b->transform
      && a->expand == b->expand
      && a->has_geometry == b->has_geometry
      && (!a->has_geometry
          || (wlr_box_equal(&a->geometry.hole, &b->geometry.hole)
              && memcmp(a->geometry.radius, b->geometry.radius, sizeof(a->geometry.radius)) == 0));
}

static void effect_composite(
    struct fx_gles_render_pass* pass, const struct fx_effect_composite* composite, struct wlr_texture* texture,
    const struct wlr_box* source_box
) {
  struct fx_effect_shader* shader = composite->shader;
  const struct fx_animation_parameters* parameters = composite->parameters;
  const enum wl_output_transform transform = composite->transform;
  const pixman_region32_t* capture_clip = composite->capture_clip;
  const pixman_region32_t* output_clip = composite->output_clip;
  const int expand = composite->expand;
  const bool update_history = composite->update_history;
  const float* corner_radius = composite->corner_radius;
  const struct wlr_box* box = &composite->box;
  const struct wlr_box* logical_box = &composite->logical_box;
  const struct fx_effect_geometry* geometry = composite->geometry;
  struct fx_renderer* renderer = pass->buffer->renderer;
  struct fx_animation_output_history* output_history = NULL;
  struct wlr_texture* previous_texture = NULL;
  struct wlr_box previous_box = {0};
  const uint32_t format = offscreen_buffer_format(pass, true);
  // A kept result goes through the history entry's result buffer, as a
  // history program's result goes through its own buffers.
  const bool cacheable = composite->cache != NULL && update_history && !fx_effect_shader_uses_history(shader);
  bool cache_result = false;
  if ((shader->previous_tex >= 0 || cacheable) && composite->history != NULL && composite->output != NULL) {
    output_history =
        animation_history_get_output(composite->history, composite->output, renderer, composite->role, update_history);
    if (output_history != NULL && update_history && !animation_history_matches(output_history, format, transform)) {
      animation_history_set_format(output_history, format, transform);
    }
    if (output_history != NULL && cacheable) {
      const bool repeated =
          output_history->has_last_key && effect_cache_key_equal(&output_history->last_key, composite->cache);
      if (!repeated) {
        // The kept result belongs to inputs that are gone.
        animation_output_history_drop_result(output_history);
        output_history->last_key = *composite->cache;
        output_history->has_last_key = true;
      }
      cache_result = repeated && composite->cache_complete;
    }
    if (shader->previous_tex >= 0
        && output_history != NULL
        && output_history->valid
        && animation_history_matches(output_history, format, transform)) {
      struct fx_framebuffer* previous = output_history->buffers[output_history->previous];
      previous_texture = fx_texture_from_buffer(&renderer->wlr_renderer, previous->buffer);
      if (previous_texture != NULL && fx_get_texture(previous_texture)->target == GL_TEXTURE_2D) {
        previous_box = (struct wlr_box){
            .width = previous_texture->width,
            .height = previous_texture->height,
        };
      } else {
        if (previous_texture != NULL) {
          wlr_texture_destroy(previous_texture);
        }
        previous_texture = NULL;
      }
    }
  }
  const bool write_history =
      update_history && !(parameters->freeze_history && output_history != NULL && output_history->valid);
  if (output_history != NULL
      && write_history
      && !output_history->allocation_failed
      && box->width > 0
      && box->height > 0
      && pass->fx_offscreen_buffers != NULL
      && pass->fx_offscreen_buffers->allocator != NULL) {
    const unsigned write = output_history->valid ? output_history->previous ^ 1 : 0;
    struct fx_framebuffer** target = cache_result ? &output_history->result : &output_history->buffers[write];
    if (cache_result) {
      // Overwritten below; valid again only once this pass submits.
      output_history->result_valid = false;
    }
    bool failed = false;
    fx_framebuffer_get_or_create_custom(
        renderer, pass->fx_offscreen_buffers->allocator, box->width, box->height, format, target, &failed
    );
    output_history->allocation_failed = failed;
    fx_framebuffer_bind(pass->buffer);
    struct fx_framebuffer* result = *target;
    struct wlr_texture* result_texture =
        !failed && result != NULL ? fx_texture_from_buffer(&renderer->wlr_renderer, result->buffer) : NULL;
    if (result_texture != NULL && fx_get_texture(result_texture)->target == GL_TEXTURE_2D) {
      const bool queued = cache_result
          ? animation_history_queue_result(
                pass, output_history, composite->cache, linear_sdr_tf(pass), pass->has_color_transform
            )
          : animation_history_queue_update(pass, output_history, write);
      if (!queued) {
        pass->animation_failed = true;
        wlr_texture_destroy(result_texture);
        goto fallback;
      }
      fx_framebuffer_bind(result);
      glViewport(0, 0, box->width, box->height);
      glDisable(GL_SCISSOR_TEST);
      glClearColor(0, 0, 0, 0);
      glClear(GL_COLOR_BUFFER_BIT);
      float history_projection[9];
      matrix_projection(history_projection, box->width, box->height, WL_OUTPUT_TRANSFORM_FLIPPED_180);
      const struct wlr_box history_box = {
          .width = box->width,
          .height = box->height,
      };
      pixman_region32_t history_clip;
      const pixman_region32_t* history_clip_ptr = NULL;
      if (capture_clip != NULL) {
        pixman_region32_init(&history_clip);
        pixman_region32_copy(&history_clip, capture_clip);
        pixman_region32_translate(&history_clip, -box->x, -box->y);
        pixman_region32_intersect_rect(&history_clip, &history_clip, 0, 0, box->width, box->height);
        history_clip_ptr = &history_clip;
      }
      draw_animation_texture(
          pass, texture, shader, parameters, &history_box, source_box, logical_box, expand, geometry, corner_radius,
          composite->pointer, composite->pointer_path, composite->audio, transform, history_clip_ptr, previous_texture,
          previous_texture != NULL ? &previous_box : NULL, history_projection, false, false, composite->blurred_texture,
          composite
      );
      if (history_clip_ptr != NULL) {
        pixman_region32_fini(&history_clip);
      }
      fx_framebuffer_bind(pass->buffer);
      glViewport(0, 0, pass->buffer->buffer->width, pass->buffer->buffer->height);
      struct fx_render_texture_options result_options = {
          .base = {
              .texture = result_texture,
              .dst_box = *box,
              .clip = output_clip,
              .filter_mode = WLR_SCALE_FILTER_NEAREST,
              .blend_mode = composite->replace ? WLR_RENDER_BLEND_MODE_NONE : WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
              .transfer_function = pass->has_color_transform ? WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR : 0,
          },
      };
      fx_render_pass_add_texture(pass, &result_options);
      wlr_texture_destroy(result_texture);
      if (composite->light != NULL) {
        emit_light(
            pass, composite, texture, source_box, previous_texture, previous_texture != NULL ? &previous_box : NULL,
            box, logical_box, geometry
        );
      }
      if (previous_texture != NULL) {
        wlr_texture_destroy(previous_texture);
      }
      return;
    }
    if (result_texture != NULL) {
      wlr_texture_destroy(result_texture);
    }
    pass->animation_failed = true;
    if (!failed) {
      output_history->allocation_failed = true;
    }
  }
fallback:
  draw_animation_texture(
      pass, texture, shader, parameters, box, source_box, logical_box, expand, geometry, corner_radius,
      composite->pointer, composite->pointer_path, composite->audio, transform, output_clip, previous_texture,
      previous_texture != NULL ? &previous_box : NULL, pass->projection_matrix, !composite->replace, true,
      composite->blurred_texture, composite
  );
  if (composite->light != NULL) {
    emit_light(
        pass, composite, texture, source_box, previous_texture, previous_texture != NULL ? &previous_box : NULL, box,
        logical_box, geometry
    );
  }
  if (previous_texture != NULL) {
    wlr_texture_destroy(previous_texture);
  }
}

// Looks the entry up without creating it or adopting `renderer`.
static struct fx_animation_output_history* effect_cache_lookup(
    struct fx_animation_history* history, struct wlr_output* output, struct fx_renderer* renderer, unsigned role,
    const struct fx_effect_cache_key* key, const struct fx_effect_light_cache* light,
    const struct fx_gles_render_pass* pass
) {
  if (history == NULL || output == NULL || key == NULL) {
    return NULL;
  }
  struct fx_animation_output_history* output_history;
  wl_list_for_each(output_history, &history->outputs, link) {
    if (output_history->output != output || output_history->role != role) {
      continue;
    }
    if (output_history->renderer != renderer
        || !output_history->result_valid
        || output_history->result == NULL
        || !effect_cache_key_equal(&output_history->result_key, key)) {
      return NULL;
    }
    // The light pyramid holds the emission of the last composite; a new or
    // reset cache has none, and only a composite fills it.
    if (light != NULL && (!light->valid || light->renderer != renderer)) {
      return NULL;
    }
    if (pass != NULL
        && (output_history->format != offscreen_buffer_format(pass, true)
            || output_history->result_sdr_tf != linear_sdr_tf(pass)
            || output_history->result_linear != pass->has_color_transform)) {
      return NULL;
    }
    return output_history;
  }
  return NULL;
}

bool fx_effect_cache_matches(
    struct fx_animation_history* history, struct wlr_output* output, struct fx_renderer* renderer, unsigned role,
    const struct fx_effect_cache_key* key, const struct fx_effect_light_cache* light,
    const struct fx_gles_render_pass* pass
) {
  return effect_cache_lookup(history, output, renderer, role, key, light, pass) != NULL;
}

bool fx_render_pass_draw_effect_cache(struct fx_gles_render_pass* pass, const struct fx_effect_composite* composite) {
  struct fx_renderer* renderer = pass->buffer->renderer;
  struct fx_animation_output_history* output_history = effect_cache_lookup(
      composite->history, composite->output, renderer, composite->role, composite->cache, composite->light, pass
  );
  if (output_history == NULL) {
    return false;
  }
  struct wlr_texture* texture = fx_texture_from_buffer(&renderer->wlr_renderer, output_history->result->buffer);
  if (texture == NULL || fx_get_texture(texture)->target != GL_TEXTURE_2D) {
    if (texture != NULL) {
      wlr_texture_destroy(texture);
    }
    // Recompute on the next frame instead of failing again.
    animation_output_history_drop_result(output_history);
    return false;
  }
  struct wlr_box box = composite->box;
  struct wlr_box logical_box = composite->logical_box;
  expand_animation_boxes(&box, &logical_box, composite->expand);
  struct fx_render_texture_options options = {
      .base = {
          .texture = texture,
          .dst_box = box,
          .clip = composite->output_clip,
          .filter_mode = WLR_SCALE_FILTER_NEAREST,
          .blend_mode = WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
          .transfer_function = pass->has_color_transform ? WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR : 0,
      },
  };
  fx_render_pass_add_texture(pass, &options);
  wlr_texture_destroy(texture);
  return true;
}

void fx_render_pass_end_workspace(struct fx_gles_render_pass* pass, const struct fx_effect_composite* composite) {
  struct wlr_texture* incoming = pop_animation_capture(pass);
  struct wlr_texture* outgoing = pop_animation_capture(pass);
  pass->workspace_incoming = incoming;
  effect_composite(pass, composite, outgoing, &composite->box);
  pass->workspace_incoming = NULL;
  wlr_texture_destroy(outgoing);
  wlr_texture_destroy(incoming);
}

// One preset per scene slot. Each pass reads the previous result and can
// sample the original input. Only the final pass writes to the destination.
static bool material_composite(
    struct fx_gles_render_pass* pass, const struct fx_effect_composite* composite, struct wlr_texture* source,
    struct fx_framebuffer* target
) {
  const struct fx_effect_shader* head = composite->shader;
  if (head->pass_count == 0 && target == pass->buffer) {
    effect_composite(pass, composite, source, &composite->box);
    return true;
  }
  struct fx_animation_history* history = composite->history;
  if (history != NULL && head->pass_count > 0 && head->uses_history && history->pass_count != head->pass_count) {
    fx_animation_history_reset(history);
    history->passes = calloc(head->pass_count, sizeof(*history->passes));
    if (history->passes == NULL) {
      pass->animation_failed = true;
      return false;
    }
    history->pass_count = head->pass_count;
    for (unsigned i = 0; i < history->pass_count; ++i) {
      fx_animation_history_init(&history->passes[i]);
    }
  }

  struct fx_framebuffer* saved = pass->buffer;
  const bool suppress = pass->suppress_updated;
  struct fx_framebuffer* buffers[2] = {0};
  struct wlr_texture* textures[2] = {0};
  bool ok = true;
  for (unsigned i = 0; i < 2 && i < head->pass_count; ++i) {
    buffers[i] = acquire_scratch_buffer(pass, true, target->buffer->width, target->buffer->height);
    if (buffers[i] != NULL) {
      textures[i] = fx_texture_from_buffer(&target->renderer->wlr_renderer, buffers[i]->buffer);
    }
    if (textures[i] == NULL || fx_get_texture(textures[i])->target != GL_TEXTURE_2D) {
      ok = false;
      break;
    }
  }

  // A later pass can sample anywhere inside the preset's box, even on partial damage.
  const struct wlr_box* box = &composite->box;
  pixman_region32_t complete;
  pixman_region32_init_rect(&complete, box->x, box->y, box->width, box->height);
  for (unsigned i = 0; ok && i <= head->pass_count; ++i) {
    const bool last = i == head->pass_count;
    struct fx_effect_composite draw = *composite;
    draw.raw_texture = source;
    if (i > 0) {
      draw.shader = head->passes[i - 1];
      draw.history = history != NULL && history->passes != NULL ? &history->passes[i - 1] : NULL;
    }
    if (!last) {
      draw.mask_disabled = true;
      draw.capture_clip = &complete;
      draw.output_clip = &complete;
    }
    pass->buffer = last ? target : buffers[i % 2];
    pass->suppress_updated = suppress || pass->buffer != saved;
    fx_framebuffer_bind(pass->buffer);
    effect_composite(pass, &draw, i == 0 ? source : textures[(i - 1) % 2], box);
  }
  pixman_region32_fini(&complete);
  pass->buffer = saved;
  pass->suppress_updated = suppress;
  fx_framebuffer_bind(saved);
  for (unsigned i = 0; i < 2; ++i) {
    if (textures[i] != NULL) {
      wlr_texture_destroy(textures[i]);
    }
    fx_scratch_release(pass->fx_offscreen_buffers, buffers[i]);
  }
  if (!ok) {
    pass->animation_failed = true;
  }
  return ok;
}

void fx_render_pass_end_effect(struct fx_gles_render_pass* pass, const struct fx_effect_composite* composite) {
  struct fx_effect_composite drawn = *composite;
  expand_animation_boxes(&drawn.box, &drawn.logical_box, composite->expand);
  struct fx_effect_geometry shifted;
  if (composite->geometry != NULL) {
    shifted = *composite->geometry;
    int dx = (drawn.box.width - composite->box.width) / 2;
    int dy = (drawn.box.height - composite->box.height) / 2;
    wlr_output_transform_coords(composite->transform, &dx, &dy);
    shifted.hole.x += dx;
    shifted.hole.y += dy;
    drawn.geometry = &shifted;
  }
  const struct wlr_box capture_box = pass->animation_boxes[pass->animation_depth - 1];
  struct wlr_texture* texture = pop_animation_capture(pass);
  if (pass->isolation_content && pass->animation_depth == pass->isolation_depth) {
    fx_render_pass_cancel_isolation(pass);
  }
  struct wlr_box source_box = drawn.box;
  source_box.x -= capture_box.x;
  source_box.y -= capture_box.y;
  effect_composite(pass, &drawn, texture, &source_box);
  wlr_texture_destroy(texture);
}

void fx_render_pass_effect_in_place(struct fx_gles_render_pass* pass, const struct fx_effect_composite* composite) {
  if (pass->fx_offscreen_buffers == NULL) {
    return;
  }
  // umbriel_mask rounds umbriel_size, so the drawn box is the node box.
  struct fx_effect_composite in_place = *composite;
  in_place.expand = 0;
  in_place.replace = true;
  const struct wlr_box target_box = {.width = pass->buffer->buffer->width, .height = pass->buffer->buffer->height};
  struct wlr_box visible;
  if (!wlr_box_intersection(&visible, &in_place.box, &target_box)) {
    return;
  }
  // Sampled from a copy: a program may read any texel of its rectangle while
  // writing others, which GL forbids on the bound target.
  struct fx_framebuffer* source =
      acquire_scratch_buffer(pass, true, pass->buffer->buffer->width, pass->buffer->buffer->height);
  if (source == NULL) {
    return;
  }
  pixman_region32_t region;
  pixman_region32_init_rect(&region, visible.x, visible.y, visible.width, visible.height);
  const bool copied = fx_render_pass_read_to_buffer(pass, &region, source, pass->buffer);
  pixman_region32_fini(&region);
  struct wlr_texture* texture =
      copied ? fx_texture_from_buffer(&pass->buffer->renderer->wlr_renderer, source->buffer) : NULL;
  // Without a copy of this frame's pixels the subtree stays as drawn.
  if (texture == NULL || fx_get_texture(texture)->target != GL_TEXTURE_2D) {
    if (texture != NULL) {
      wlr_texture_destroy(texture);
    }
    fx_scratch_release(pass->fx_offscreen_buffers, source);
    pass->animation_failed = true;
    fx_framebuffer_bind(pass->buffer);
    struct fx_renderer* renderer = pass->buffer->renderer;
    if (!renderer->in_place_copy_failure_logged) {
      renderer->in_place_copy_failure_logged = true;
      wlr_log(WLR_ERROR, "Cannot copy the target for an in-place effect; drawing it without the effect");
    }
    return;
  }
  material_composite(pass, &in_place, texture, pass->buffer);
  wlr_texture_destroy(texture);
  fx_scratch_release(pass->fx_offscreen_buffers, source);
}

void fx_render_pass_end_animation(
    struct fx_gles_render_pass* pass, struct fx_effect_shader* shader, const struct fx_animation_parameters* parameters,
    const struct wlr_box* box, const struct wlr_box* logical_box, enum wl_output_transform transform,
    const pixman_region32_t* clip, int expand
) {
  const struct fx_effect_composite composite = {
      .shader = shader,
      .parameters = parameters,
      .box = *box,
      .logical_box = *logical_box,
      .transform = transform,
      .expand = expand,
      .capture_clip = clip,
      .output_clip = clip,
  };
  fx_render_pass_end_effect(pass, &composite);
}

static void setup_blending(enum wlr_render_blend_mode mode) {
  switch (mode) {
  case WLR_RENDER_BLEND_MODE_PREMULTIPLIED:
    glEnable(GL_BLEND);
    break;
  case WLR_RENDER_BLEND_MODE_NONE:
    glDisable(GL_BLEND);
    break;
  }
}

// Decodes an SDR color channel with the pass sdr_tf.
static float sdr_to_linear(const struct fx_gles_render_pass* pass, float electrical) {
  electrical = fmaxf(electrical, 0.0F);
  if (pass->sdr_tf == WLR_COLOR_TRANSFER_FUNCTION_GAMMA22) {
    return powf(electrical, 2.2F);
  }
  return electrical <= 0.04045F ? electrical / 12.92F : powf((electrical + 0.055F) / 1.055F, 2.4F);
}

// The second pass of a cast shadow: the vertical blur, cut out where the caster draws.
static const char cast_shadow_vertical_src[] =
    "uniform vec2 shadow_step; uniform vec2 shadow_offset;\n"
    "uniform sampler2D shadow_mask; uniform vec2 shadow_mask_size; uniform vec4 shadow_color;\n"
    "uniform vec4 shadow_outline; uniform vec4 shadow_outline_radius;\n"
    "uniform bool shadow_nearest;\n"
    "float shadow_sample(vec2 uv) {\n"
    " if (!shadow_nearest) return umbriel_sample(uv).a;\n"
    " vec2 p = uv * umbriel_size - 0.5; vec2 f = fract(p);\n"
    " vec2 lo = vec2(0.5) / umbriel_size; vec2 hi = vec2(1.0) - lo;\n"
    " vec2 base = (floor(p) + 0.5) / umbriel_size;\n"
    " vec2 step = vec2(1.0) / umbriel_size;\n"
    " float a = umbriel_sample(clamp(base, lo, hi)).a;\n"
    " float b = umbriel_sample(clamp(base + vec2(step.x, 0.0), lo, hi)).a;\n"
    " float c = umbriel_sample(clamp(base + vec2(0.0, step.y), lo, hi)).a;\n"
    " float d = umbriel_sample(clamp(base + step, lo, hi)).a;\n"
    " return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);\n"
    "}\n"
    // How much of the pixel the window's outline leaves uncovered, as box_shadow.frag computes it.
    "float shadow_uncovered(vec2 uv) {\n"
    " vec2 half_size = shadow_outline.zw * 0.5;\n"
    " vec2 p = uv * shadow_mask_size - shadow_outline.xy - half_size;\n"
    " float r = p.y < 0.0 ? (p.x < 0.0 ? shadow_outline_radius.x : shadow_outline_radius.y)\n"
    "                     : (p.x < 0.0 ? shadow_outline_radius.w : shadow_outline_radius.z);\n"
    " return smoothstep(-0.5, 0.5, umbriel_rounded_rect_distance(p, half_size, r));\n"
    "}\n"
    // The caster cuts the shadow out wherever it draws, however translucent: its alpha cannot tell a translucent
    // pixel from a partly covered one, only the outline can. On the outline's antialiased pixels the shadow shows by
    // the missing coverage, unless the caster also draws beyond them (a glow), where the shadow is cut out too.
    // Pinned by umbrielfx/tests/effects.c (cast-shadow-edge).
    "float shadow_hole(vec2 uv) {\n"
    " float hole = 1.0 - smoothstep(0.0, 0.003921569, texture2D(shadow_mask, uv).a);\n"
    " float uncovered = shadow_uncovered(uv);\n"
    " if (hole >= 1.0 || uncovered <= 0.0 || uncovered >= 1.0) return hole;\n"
    " float lowest = 1.0;\n"
    " for (int y = -1; y <= 1; y++) {\n"
    "  for (int x = -1; x <= 1; x++) {\n"
    "   lowest = min(lowest, texture2D(shadow_mask, uv + vec2(float(x), float(y)) / shadow_mask_size).a);\n"
    "  }\n"
    " }\n"
    " return max(hole, uncovered * (1.0 - smoothstep(0.0, 0.003921569, lowest)));\n"
    "}\n"
    "vec4 animation(vec2 uv) {\n"
    " float hole = shadow_hole(uv);\n"
    " if (hole <= 0.0) return vec4(0.0);\n"
    " float a = 0.0; float total = 0.0;\n"
    " for (int i = -8; i <= 8; i++) {\n"
    "  float distance = float(i) / 4.0;\n"
    "  float weight = exp(-0.5 * distance * distance);\n"
    "  a += shadow_sample(clamp(uv - shadow_offset + float(i) * shadow_step,\n"
    "       vec2(0.5) / umbriel_size, vec2(1.0) - vec2(0.5) / umbriel_size)) * weight;\n"
    "  total += weight;\n"
    " } return shadow_color * (a / total) * hole;\n"
    "}\n";

static struct fx_effect_shader* create_cast_shadow_vertical(struct fx_renderer* renderer) {
  char source[sizeof(FX_CORNER_SHAPE_GLSL_DEFINE) + sizeof(corner_shape_glsl_src) + sizeof(cast_shadow_vertical_src)];
  snprintf(
      source, sizeof(source), "%s%s%s", FX_CORNER_SHAPE_GLSL_DEFINE, corner_shape_glsl_src, cast_shadow_vertical_src
  );
  return fx_effect_shader_create(&renderer->wlr_renderer, FX_EFFECT_ANIMATION, source, "internal shadow vertical");
}

bool fx_render_pass_end_animation_shadow(
    struct fx_gles_render_pass* pass, float softness, float offset_x, float offset_y, const float color[4],
    const struct clipped_fregion* outline, float outline_outset, const pixman_region32_t* clip,
    struct wlr_texture** out_caster
) {
  if (out_caster != NULL) {
    *out_caster = NULL;
  }
  struct fx_renderer* renderer = pass->buffer->renderer;
  if (!renderer->animation_shadow_attempted) {
    renderer->animation_shadow_attempted = true;
    // Two bounded separable passes, independent of shadow softness. The
    // analytic shadow also uses sigma = softness / 2 and a finite extent.
    renderer->animation_shadow_horizontal = fx_effect_shader_create(
        &renderer->wlr_renderer, FX_EFFECT_ANIMATION,
        "uniform vec2 shadow_step;\n"
        "vec4 animation(vec2 uv) {\n"
        " float a = 0.0; float total = 0.0;\n"
        " for (int i = -8; i <= 8; i++) {\n"
        "  float distance = float(i) / 4.0;\n"
        "  float weight = exp(-0.5 * distance * distance);\n"
        "  a += umbriel_sample(clamp(uv + float(i) * shadow_step,\n"
        "       vec2(0.5) / umbriel_size, vec2(1.0) - vec2(0.5) / umbriel_size)).a * weight;\n"
        "  total += weight;\n"
        " } return vec4(a / total);\n"
        "}\n",
        "internal shadow horizontal"
    );
    renderer->animation_shadow_vertical = create_cast_shadow_vertical(renderer);
  }
  struct fx_effect_shader* horizontal = renderer->animation_shadow_horizontal;
  struct fx_effect_shader* vertical = renderer->animation_shadow_vertical;
  // The blur pass leases its own scratch buffer, so the caster below it stays in_use while sampled.
  const struct wlr_box caster_box = pass->animation_boxes[pass->animation_depth - 1];
  struct wlr_texture* caster = pass->animation_textures[pass->animation_depth - 1];
  const struct wlr_box full = {.width = caster->width, .height = caster->height};
  // Render the horizontal result on a grid matching the kernel spacing.
  // Linear reconstruction then interpolates between taps instead of leaving
  // visible bands at large softness.
  const float reduction = fmaxf(1.0F, softness / 8.0F);
  const struct wlr_box reduced = {
      .width = (int)ceilf(full.width / reduction),
      .height = (int)ceilf(full.height / reduction),
  };
  if (horizontal == NULL || vertical == NULL || !push_capture(pass, &reduced, false)) {
    wlr_texture_destroy(pop_animation_capture(pass));
    return false;
  }
  const struct fx_animation_parameters params = {0};
  glUseProgram(horizontal->program);
  glUniform2f(glGetUniformLocation(horizontal->program, "shadow_step"), softness / (8.0F * full.width), 0);
  draw_animation_texture(
      pass, caster, horizontal, &params, &reduced, &full, &full, 0, NULL, NULL, NULL, NULL, NULL,
      WL_OUTPUT_TRANSFORM_NORMAL, NULL, NULL, NULL, pass->projection_matrix, true, true, NULL, NULL
  );
  struct wlr_texture* blurred = pop_animation_capture(pass);
  struct fx_framebuffer* caster_fb = NULL;
  pop_animation_capture_fb(pass, &caster_fb);
  glUseProgram(vertical->program);
  glUniform1i(
      glGetUniformLocation(vertical->program, "shadow_nearest"),
      pass->has_color_transform && !renderer->exts.half_float_linear
  );
  glUniform2f(glGetUniformLocation(vertical->program, "shadow_step"), 0, softness / (8.0F * full.height));
  glUniform2f(glGetUniformLocation(vertical->program, "shadow_offset"), offset_x / full.width, offset_y / full.height);
  float premult[4] = {color[0], color[1], color[2], color[3]};
  for (unsigned i = 0; i < 3; i++) {
    premult[i] = (pass->has_color_transform ? sdr_to_linear(pass, premult[i]) : premult[i]) * premult[3];
  }
  glUniform4fv(glGetUniformLocation(vertical->program, "shadow_color"), 1, premult);
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, fx_get_texture(caster)->tex);
  glUniform1i(glGetUniformLocation(vertical->program, "shadow_mask"), 1);
  glUniform2f(glGetUniformLocation(vertical->program, "shadow_mask_size"), full.width, full.height);
  glUniform4f(
      glGetUniformLocation(vertical->program, "shadow_outline"), outline->area.x - caster_box.x - outline_outset,
      outline->area.y - caster_box.y - outline_outset, outline->area.width + 2 * outline_outset,
      outline->area.height + 2 * outline_outset
  );
  glUniform4f(
      glGetUniformLocation(vertical->program, "shadow_outline_radius"), outline->corners.top_left,
      outline->corners.top_right, outline->corners.bottom_right, outline->corners.bottom_left
  );
  glUniform1i(glGetUniformLocation(vertical->program, "umbriel_corner_shape"), renderer->corner_shape);
  draw_animation_texture(
      pass, blurred, vertical, &params, &caster_box, &reduced, &reduced, 0, NULL, NULL, NULL, NULL, NULL,
      WL_OUTPUT_TRANSFORM_NORMAL, clip, NULL, NULL, pass->projection_matrix, true, true, NULL, NULL
  );
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, 0);
  glActiveTexture(GL_TEXTURE0);
  wlr_texture_destroy(blurred);
  if (out_caster != NULL) {
    assert(pass->shadow_caster_fb == NULL);
    pass->shadow_caster_fb = caster_fb;
    *out_caster = caster;
  } else {
    wlr_texture_destroy(caster);
    fx_scratch_release(pass->fx_offscreen_buffers, caster_fb);
  }
  return true;
}

static void
render_pass_mark_updated(struct fx_gles_render_pass* pass, const struct wlr_box* box, const pixman_region32_t* clip) {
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

static float color_to_linear_premult(const struct fx_gles_render_pass* pass, float electrical, float alpha) {
  return alpha == 0.0F ? 0.0F : sdr_to_linear(pass, electrical / alpha) * alpha;
}

static struct wlr_render_color pass_color(struct fx_gles_render_pass* pass, const struct wlr_render_color* color) {
  if (!pass->has_color_transform) {
    return *color;
  }
  return (struct wlr_render_color){
      .r = color_to_linear_premult(pass, color->r, color->a),
      .g = color_to_linear_premult(pass, color->g, color->a),
      .b = color_to_linear_premult(pass, color->b, color->a),
      .a = color->a,
  };
}

static float* pass_gradient_colors(struct fx_gles_render_pass* pass, const struct fx_gradient* gradient) {
  if (!pass->has_color_transform) {
    return gradient->colors;
  }
  float* colors = calloc(gradient->count * 4, sizeof(float));
  if (colors == NULL) {
    return NULL;
  }
  for (int i = 0; i < gradient->count; i++) {
    const float* input = &gradient->colors[i * 4];
    float* output = &colors[i * 4];
    output[0] = color_to_linear_premult(pass, input[0], input[3]);
    output[1] = color_to_linear_premult(pass, input[1], input[3]);
    output[2] = color_to_linear_premult(pass, input[2], input[3]);
    output[3] = input[3];
  }
  return colors;
}

static bool apply_clip_region(
    pixman_region32_t* clip_region, const struct wlr_box* clipped_region_box, const struct fx_corner_fradii* corners,
    bool inside
) {
  if (wlr_box_empty(clipped_region_box)) {
    return false;
  }

  if (inside) {
    pixman_region32_intersect_rect(
        clip_region, clip_region, clipped_region_box->x, clipped_region_box->y, clipped_region_box->width,
        clipped_region_box->height
    );
    return true;
  }

  // The shader owns the rounded boundary. Remove only the central cross that
  // is certainly inside the hole, leaving every corner pixel for exact GPU
  // coverage. Smooth G2 corners extend up to FX_SMOOTH_CORNER_EXTENT * r
  // (clamped to half_min) from each edge.
  const float half_min = (float)fmin(clipped_region_box->width, clipped_region_box->height) * 0.5f;
  const int top = ceilf(fminf(fmaxf(corners->top_left, corners->top_right) * (float)FX_SMOOTH_CORNER_EXTENT, half_min));
  const int bottom =
      ceilf(fminf(fmaxf(corners->bottom_left, corners->bottom_right) * (float)FX_SMOOTH_CORNER_EXTENT, half_min));
  const int left =
      ceilf(fminf(fmaxf(corners->top_left, corners->bottom_left) * (float)FX_SMOOTH_CORNER_EXTENT, half_min));
  const int right =
      ceilf(fminf(fmaxf(corners->top_right, corners->bottom_right) * (float)FX_SMOOTH_CORNER_EXTENT, half_min));

  const int horizontal_height = clipped_region_box->height - top - bottom;
  if (horizontal_height > 0) {
    pixman_region32_t horizontal;
    pixman_region32_init_rect(
        &horizontal, clipped_region_box->x, clipped_region_box->y + top, clipped_region_box->width, horizontal_height
    );
    pixman_region32_subtract(clip_region, clip_region, &horizontal);
    pixman_region32_fini(&horizontal);
  }

  const int vertical_width = clipped_region_box->width - left - right;
  if (vertical_width > 0) {
    pixman_region32_t vertical;
    pixman_region32_init_rect(
        &vertical, clipped_region_box->x + left, clipped_region_box->y, vertical_width, clipped_region_box->height
    );
    pixman_region32_subtract(clip_region, clip_region, &vertical);
    pixman_region32_fini(&vertical);
  }

  return true;
}

static bool color_primaries_equal(const struct wlr_color_primaries* a, const struct wlr_color_primaries* b) {
  return a->red.x == b->red.x
      && a->red.y == b->red.y
      && a->green.x == b->green.x
      && a->green.y == b->green.y
      && a->blue.x == b->blue.x
      && a->blue.y == b->blue.y
      && a->white.x == b->white.x
      && a->white.y == b->white.y;
}

static void transpose_color_matrix(float out[static 9], const float matrix[static 9]) {
  out[0] = matrix[0];
  out[1] = matrix[3];
  out[2] = matrix[6];
  out[3] = matrix[1];
  out[4] = matrix[4];
  out[5] = matrix[7];
  out[6] = matrix[2];
  out[7] = matrix[5];
  out[8] = matrix[8];
}

struct output_transform_state {
  float matrix[9];
  enum wlr_color_transfer_function tf;
  struct wlr_color_transform_lut_3x1d* lut;
  struct wlr_color_transform* icc;
  bool has_matrix;
  bool has_eotf;
};

static bool output_transform_collect(struct output_transform_state* state, struct wlr_color_transform* transform) {
  switch (transform->type) {
  case COLOR_TRANSFORM_MATRIX: {
    if (state->has_matrix || state->has_eotf || state->icc != NULL || state->lut != NULL) {
      return false;
    }
    struct wlr_color_transform_matrix* matrix = wl_container_of(transform, matrix, base);
    transpose_color_matrix(state->matrix, matrix->matrix);
    state->has_matrix = true;
    return true;
  }
  case COLOR_TRANSFORM_INVERSE_EOTF: {
    if (state->has_eotf || state->icc != NULL || state->lut != NULL) {
      return false;
    }
    struct wlr_color_transform_inverse_eotf* eotf = wlr_color_transform_inverse_eotf_from_base(transform);
    state->tf = eotf->tf;
    state->has_eotf = true;
    return true;
  }
  case COLOR_TRANSFORM_LUT_3X1D:
    if (state->lut != NULL) {
      return false;
    }
    state->lut = color_transform_lut_3x1d_from_base(transform);
    return state->lut->dim > 0;
  case COLOR_TRANSFORM_PIPELINE: {
    struct wlr_color_transform_pipeline* pipeline = wl_container_of(transform, pipeline, base);
    for (size_t i = 0; i < pipeline->len; i++) {
      if (!output_transform_collect(state, pipeline->transforms[i])) {
        return false;
      }
    }
    return true;
  }
  case COLOR_TRANSFORM_LCMS2:
    if (state->icc != NULL || state->has_matrix || state->has_eotf || state->lut != NULL) {
      return false;
    }
    state->icc = transform;
    return true;
  }
  return false;
}

static void log_unsupported_output_transform(void) {
  static struct timespec last_log;
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  if (last_log.tv_sec != 0 && now.tv_sec - last_log.tv_sec < 5) {
    return;
  }
  last_log = now;
  wlr_log(WLR_ERROR, "Unsupported output color transform");
}

static bool
upload_color_table(size_t width, size_t height, GLenum format, GLint filter, const uint8_t* data, GLuint* texture) {
  GLint max_size;
  glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_size);
  if (width > (size_t)max_size || height > (size_t)max_size) {
    return false;
  }

  while (glGetError() != GL_NO_ERROR) {
  }
  glGenTextures(1, texture);
  glBindTexture(GL_TEXTURE_2D, *texture);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  GLint alignment;
  glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexImage2D(GL_TEXTURE_2D, 0, format, width, height, 0, format, GL_UNSIGNED_BYTE, data);
  glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
  glBindTexture(GL_TEXTURE_2D, 0);
  bool upload_failed = false;
  while (glGetError() != GL_NO_ERROR) {
    upload_failed = true;
  }
  if (upload_failed || *texture == 0) {
    glDeleteTextures(1, texture);
    *texture = 0;
    return false;
  }
  return true;
}

static bool upload_lut_texture(const struct wlr_color_transform_lut_3x1d* lut, GLuint* texture) {
  if (lut->dim > INT32_MAX / 6) {
    return false;
  }
  uint8_t* data = malloc(lut->dim * 3 * 2);
  if (data == NULL) {
    return false;
  }
  for (size_t i = 0; i < lut->dim * 3; i++) {
    data[i * 2] = lut->lut_3x1d[i] >> 8;
    data[i * 2 + 1] = lut->lut_3x1d[i] & 0xFF;
  }
  const bool uploaded = upload_color_table(lut->dim, 3, GL_LUMINANCE_ALPHA, GL_NEAREST, data, texture);
  free(data);
  return uploaded;
}

enum { ICC_LUT_DIM = 65, ICC_LUT_TILES_PER_ROW = 8 };

static float icc_input_coordinate(size_t index, bool decode) {
  const float value = (float)index / (ICC_LUT_DIM - 1);
  // Sample the output transform on a grid uniform in sRGB code values so
  // small steps in linear light near black still have enough samples.
  if (decode) {
    return value;
  }
  return value <= 0.04045f ? value / 12.92f : powf((value + 0.055f) / 1.055f, 2.4f);
}

static bool upload_icc_lut_texture(struct wlr_color_transform* transform, bool decode, GLuint* texture) {
  const size_t dim = ICC_LUT_DIM;
  const size_t columns = ICC_LUT_TILES_PER_ROW;
  // Each B slice contains two adjacent RGB tiles for the high and low bytes.
  // Bilinear filtering on each tile and interpolation between B slices give
  // trilinear RGB16 sampling on GLES2 without requiring a 3D texture extension.
  const size_t width = 2 * columns * dim;
  const size_t height = ((dim + columns - 1) / columns) * dim;
  uint8_t* data = calloc(width * height, 3);
  if (data == NULL) {
    return false;
  }
  float coordinates[ICC_LUT_DIM];
  for (size_t i = 0; i < dim; i++) {
    coordinates[i] = icc_input_coordinate(i, decode);
  }
  for (size_t b = 0; b < dim; b++) {
    const size_t tile_x = 2 * (b % columns) * dim;
    const size_t tile_y = (b / columns) * dim;
    for (size_t g = 0; g < dim; g++) {
      for (size_t r = 0; r < dim; r++) {
        const float in[3] = {coordinates[r], coordinates[g], coordinates[b]};
        float out[3];
        wlr_color_transform_eval(transform, out, in);
        uint8_t* high = &data[3 * ((tile_y + g) * width + tile_x + r)];
        uint8_t* low = high + 3 * dim;
        for (size_t channel = 0; channel < 3; channel++) {
          if (!isfinite(out[channel])) {
            free(data);
            return false;
          }
          // The inverse returns extended linear sRGB; reserve [-1, 2] to
          // keep typical wide-gamut display coordinates through composition.
          const float value = decode ? (out[channel] + 1.0f) / 3.0f : out[channel];
          const uint16_t code = lroundf(fminf(fmaxf(value, 0.0f), 1.0f) * UINT16_MAX);
          high[channel] = code >> 8;
          low[channel] = code & 0xff;
        }
      }
    }
  }
  const bool uploaded = upload_color_table(width, height, GL_RGB, GL_LINEAR, data, texture);
  free(data);
  return uploaded;
}

void fx_lut_texture_destroy(struct fx_lut_texture* lut) {
  wl_list_remove(&lut->link);
  wlr_addon_finish(&lut->addon);

  struct wlr_egl_context prev_ctx;
  if (wlr_egl_make_current(lut->renderer->egl, &prev_ctx)) {
    push_fx_debug(lut->renderer);
    glDeleteTextures(1, &lut->texture);
    pop_fx_debug(lut->renderer);
    wlr_egl_restore_context(&prev_ctx);
  } else {
    wlr_log(WLR_ERROR, "Failed to activate EGL context while destroying an LUT texture");
  }
  free(lut);
}

static void lut_texture_handle_destroy(struct wlr_addon* addon) {
  struct fx_lut_texture* lut = wl_container_of(addon, lut, addon);
  fx_lut_texture_destroy(lut);
}

static const struct wlr_addon_interface lut_texture_addon_impl = {
    .name = "fx_lut_texture",
    .destroy = lut_texture_handle_destroy,
};

static struct fx_lut_texture*
get_or_create_lut_texture(struct fx_renderer* renderer, struct wlr_color_transform* transform, bool decode) {
  struct wlr_addon* addon = wlr_addon_find(&transform->addons, renderer, &lut_texture_addon_impl);
  if (addon != NULL) {
    struct fx_lut_texture* lut = NULL;
    return wl_container_of(addon, lut, addon);
  }

  struct fx_lut_texture* lut = calloc(1, sizeof(*lut));
  if (lut == NULL) {
    return NULL;
  }
  lut->renderer = renderer;
  bool uploaded;
  if (transform->type == COLOR_TRANSFORM_LCMS2) {
    lut->dim = ICC_LUT_DIM;
    uploaded = upload_icc_lut_texture(transform, decode, &lut->texture);
  } else {
    struct wlr_color_transform_lut_3x1d* table = color_transform_lut_3x1d_from_base(transform);
    lut->dim = table->dim;
    uploaded = upload_lut_texture(table, &lut->texture);
  }
  if (!uploaded) {
    free(lut);
    return NULL;
  }

  wlr_addon_init(&lut->addon, &transform->addons, renderer, &lut_texture_addon_impl);
  wl_list_insert(&renderer->lut_textures, &lut->link);
  return lut;
}

static void draw_texture(
    struct fx_gles_render_pass* pass, const struct fx_render_texture_options* fx_options,
    const pixman_region32_t* clip_region
) {
  const struct wlr_render_texture_options* options = &fx_options->base;
  struct fx_renderer* renderer = pass->buffer->renderer;
  struct fx_texture* texture = fx_get_texture(options->texture);

  struct tex_shader* shader = NULL;

  const bool has_sampling_clip = !wlr_fbox_empty(&fx_options->sampling_clip_box);
  bool use_effects = has_sampling_clip
      || !fx_corner_fradii_is_empty(&fx_options->corners)
      || clipped_fregion_is_valid(&fx_options->clipped_region);
  // A non-empty sample box selects the clamp variant. Everything else runs
  // the same fetch as before the clamp existed, so a driver only ever sees
  // the extra uniform on fractionally cropped surfaces. Clamping in every
  // fetch caused constant flicker and tearing on NVIDIA.
  bool use_clamp = !wlr_fbox_empty(&fx_options->sample_box);
  switch (texture->target) {
  case GL_TEXTURE_2D:
    if (texture->has_alpha) {
      shader = use_clamp ? (use_effects ? &renderer->shaders.tex_clamp_effects_rgba : &renderer->shaders.tex_clamp_rgba)
                         : (use_effects ? &renderer->shaders.tex_effects_rgba : &renderer->shaders.tex_rgba);
    } else {
      shader = use_clamp ? (use_effects ? &renderer->shaders.tex_clamp_effects_rgbx : &renderer->shaders.tex_clamp_rgbx)
                         : (use_effects ? &renderer->shaders.tex_effects_rgbx : &renderer->shaders.tex_rgbx);
    }
    break;
  case GL_TEXTURE_EXTERNAL_OES:
    // EGL_EXT_image_dma_buf_import_modifiers requires
    // GL_OES_EGL_image_external
    assert(renderer->exts.OES_egl_image_external);
    shader = use_clamp ? (use_effects ? &renderer->shaders.tex_clamp_effects_ext : &renderer->shaders.tex_clamp_ext)
                       : (use_effects ? &renderer->shaders.tex_effects_ext : &renderer->shaders.tex_ext);
    break;
  default:
    abort();
  }

  struct wlr_box dst_box;
  struct wlr_fbox src_fbox;
  wlr_render_texture_options_get_src_box(options, &src_fbox);
  wlr_render_texture_options_get_dst_box(options, &dst_box);
  float alpha = wlr_render_texture_options_get_alpha(options);

  const struct wlr_box* clip_box = &dst_box;
  if (!wlr_box_empty(fx_options->clip_box)) {
    clip_box = fx_options->clip_box;
  }

  src_fbox.x /= options->texture->width;
  src_fbox.y /= options->texture->height;
  src_fbox.width /= options->texture->width;
  src_fbox.height /= options->texture->height;

  // Texel centers of the first and last sampleable texel, so a clamped
  // coordinate lands on a texel rather than between two.
  const struct wlr_fbox sample_box = fx_options->sample_box;
  const float sample_bounds[4] = {
      (sample_box.x + 0.5) / options->texture->width,
      (sample_box.y + 0.5) / options->texture->height,
      (sample_box.x + sample_box.width - 0.5) / options->texture->width,
      (sample_box.y + sample_box.height - 0.5) / options->texture->height,
  };

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f("dst_box (WxH, X, Y): %dx%d, %d, %d", dst_box.width, dst_box.height, dst_box.x, dst_box.y);
  TRACY_ZONE_TEXT_f("clip_box (WxH, X, Y): %dx%d, %d, %d", clip_box->width, clip_box->height, clip_box->x, clip_box->y);
  TRACY_ZONE_TEXT_f("src_box (WxH, X, Y): %lfx%lf, %lf, %lf", src_fbox.width, src_fbox.height, src_fbox.x, src_fbox.y);
  TRACY_ZONE_TEXT_f(
      "Shader Type: %s",
      use_effects ? (shader == &renderer->shaders.tex_effects_rgba       ? "Effects RGBA"
                         : shader == &renderer->shaders.tex_effects_rgbx ? "Effects RGBX"
                                                                         : "Effects EXT")
                  : (shader == &renderer->shaders.tex_rgba       ? "RGBA"
                         : shader == &renderer->shaders.tex_rgbx ? "RGBX"
                                                                 : "EXT")
  );
  push_fx_debug(renderer);

  bool has_alpha = texture->has_alpha || alpha < 1.0 || use_effects || fx_options->region_mask != NULL;
  TRACY_ZONE_TEXT_f("Has Alpha: %d", has_alpha);
  setup_blending(!has_alpha ? WLR_RENDER_BLEND_MODE_NONE : options->blend_mode);

  render_pass_mark_updated(pass, &dst_box, clip_region);

  glUseProgram(shader->program);

  // A curve the named enum cannot express decodes through an exponent or a
  // 3x1D or ICC LUT. These are resolved before the source texture binds, so a LUT
  // upload cannot disturb unit 0.
  const bool source_power = fx_options->transfer_function_power > 0.0F;
  struct wlr_color_transform* decode = fx_options->decode_transform;
  const bool source_icc = decode != NULL && decode->type == COLOR_TRANSFORM_LCMS2;
  struct fx_lut_texture* source_lut = NULL;
  if (source_icc || (decode != NULL && decode->type == COLOR_TRANSFORM_LUT_3X1D)) {
    source_lut = get_or_create_lut_texture(renderer, decode, true);
  }
  if (fx_options->decode_transform != NULL && source_lut == NULL && !renderer->content_decode_fallback_logged) {
    renderer->content_decode_fallback_logged = true;
    wlr_log(WLR_ERROR, "Cannot apply the content decode transform; content decodes through the frame's SDR curve");
  }

  glActiveTexture(GL_TEXTURE0);
  glBindTexture(texture->target, texture->tex);

  switch (options->filter_mode) {
  case WLR_SCALE_FILTER_BILINEAR:
    glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    break;
  case WLR_SCALE_FILTER_NEAREST:
    glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    break;
  }

  glUniform1i(shader->tex, 0);
  glUniform1f(shader->alpha, alpha);

  struct wlr_color_primaries primaries_srgb;
  wlr_color_primaries_from_named(&primaries_srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);
  const float lum_multiplier = options->luminance_multiplier != NULL ? *options->luminance_multiplier : 1.0F;
  const bool primaries_passthrough =
      options->primaries == NULL || color_primaries_equal(options->primaries, &primaries_srgb);
  // Only untagged content inherits the pass's SDR curve. Explicit sRGB is
  // the piecewise curve requested by compound_power_2_4 in color-management-v1.
  enum wlr_color_transfer_function source_tf = options->transfer_function;
  if (source_tf == 0) {
    source_tf = pass->sdr_tf;
  }
  const enum wlr_color_transfer_function target_tf =
      pass->has_color_transform ? WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR : pass->sdr_tf;
  const bool color_passthrough = source_tf == target_tf
      && primaries_passthrough
      && lum_multiplier == 1.0F
      && !fx_options->map_hdr_to_sdr
      && !source_power
      && source_lut == NULL;

  float primaries_matrix[9];
  if (primaries_passthrough) {
    wlr_matrix_identity(primaries_matrix);
  } else {
    float matrix[9];
    color_primaries_transform_relative_colorimetric(options->primaries, &primaries_srgb, matrix);
    transpose_color_matrix(primaries_matrix, matrix);
  }
  const int lut_tf = source_icc ? FX_TRANSFER_FUNCTION_ICC_LUT : FX_TRANSFER_FUNCTION_LUT;
  const int decode_tf = source_power ? FX_TRANSFER_FUNCTION_POWER : source_lut != NULL ? lut_tf : 0;
  glUniform1i(shader->source_tf, color_passthrough ? 0 : decode_tf != 0 ? decode_tf : (int)source_tf);
  glUniform1f(shader->source_tf_power, source_power ? fx_options->transfer_function_power : 1.0F);
  // Set even without a LUT: GLES rejects a draw whose samplerExternalOES tex
  // and sampler2D source_lut share a unit.
  glUniform1i(shader->source_lut, 2);
  if (source_lut != NULL) {
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, source_lut->texture);
    glUniform1f(shader->source_lut_dim, source_lut->dim);
    glActiveTexture(GL_TEXTURE0);
  }
  glUniformMatrix3fv(shader->primaries_matrix, 1, GL_FALSE, primaries_matrix);
  glUniform1f(shader->lum_multiplier, lum_multiplier);
  glUniform2f(
      shader->source_luminances, fx_options->luminances != NULL ? fx_options->luminances->min : 0.01F,
      fx_options->luminances != NULL ? fx_options->luminances->max : 100.0F
  );
  glUniform1i(shader->target_tf, color_passthrough ? 0 : target_tf);
  glUniform1i(shader->map_hdr_to_sdr, fx_options->map_hdr_to_sdr);

  bind_region_mask(fx_options, shader->has_region_mask, shader->region_mask, shader->region_mask_matrix);
  glUniform1f(shader->discard_transparent, fx_options->discard_transparent);
  if (use_clamp) {
    glUniform4f(shader->sample_bounds, sample_bounds[0], sample_bounds[1], sample_bounds[2], sample_bounds[3]);
  }

  if (use_effects) {
    struct fx_corner_fradii corners = fx_options->corners;
    const struct wlr_box clipped_region_box = fx_options->clipped_region.area;
    struct fx_corner_fradii clipped_region_corners = fx_options->clipped_region.corners;

    if (has_sampling_clip) {
      glUniform2f(shader->effects.size, fx_options->sampling_clip_box.width, fx_options->sampling_clip_box.height);
      glUniform2f(shader->effects.position, fx_options->sampling_clip_box.x, fx_options->sampling_clip_box.y);
    } else {
      glUniform2f(shader->effects.size, clip_box->width, clip_box->height);
      glUniform2f(shader->effects.position, clip_box->x, clip_box->y);
    }
    uniform_corner_radii_set(&shader->effects.radius, &corners);

    glUniform2f(shader->effects.clip_size, clipped_region_box.width, clipped_region_box.height);

    glUniform1i(shader->effects.clip_inside, fx_options->clipped_region.inside);
    glUniform2f(shader->effects.clip_position, clipped_region_box.x, clipped_region_box.y);
    uniform_corner_radii_set(&shader->effects.clip_radius, &clipped_region_corners);
    glUniform1i(shader->effects.corner_shape, renderer->corner_shape);
  }

  set_proj_matrix(shader->proj, pass->projection_matrix, &dst_box);
  if (!wlr_fbox_empty(&fx_options->sampling_box)) {
    const struct wlr_fbox sampling_box = fx_options->sampling_box;
    float tex_matrix[9];
    make_tex_matrix(tex_matrix, options->transform, &src_fbox);
    // Rasterize whole pixels, but map their centers through the continuous
    // rectangle. Refitting the texture to dst_box makes stationary details
    // wobble when opposite edges round on different frames.
    wlr_matrix_translate(
        tex_matrix, (dst_box.x - sampling_box.x) / sampling_box.width,
        (dst_box.y - sampling_box.y) / sampling_box.height
    );
    wlr_matrix_scale(tex_matrix, dst_box.width / sampling_box.width, dst_box.height / sampling_box.height);
    glUniformMatrix3fv(shader->tex_proj, 1, GL_FALSE, tex_matrix);
  } else {
    set_tex_matrix(shader->tex_proj, options->transform, &src_fbox);
  }

  render(&dst_box, clip_region, shader->pos_attrib);

  glBindTexture(texture->target, 0);
  unbind_region_mask(fx_options);
  if (source_lut != NULL) {
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
  }

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

// Adds the part of region under the box's rounded corners to corner_region.
static void collect_corners(
    pixman_region32_t* corner_region, const pixman_region32_t* region, const struct wlr_box* box,
    const struct fx_corner_fradii* corners
) {
  if (fx_corner_fradii_is_empty(corners)) {
    return;
  }
  pixman_region32_t box_corners;
  pixman_region32_init(&box_corners);
  pixman_region32_intersect_rect(&box_corners, region, box->x, box->y, box->width, box->height);
  apply_clip_region(&box_corners, box, corners, false);
  pixman_region32_union(corner_region, corner_region, &box_corners);
  pixman_region32_fini(&box_corners);
}

void fx_render_pass_add_texture(struct fx_gles_render_pass* pass, const struct fx_render_texture_options* fx_options) {
  if (fx_get_texture(fx_options->base.texture)->capture_blocked) {
    pass->capture_blocked = true;
    return;
  }

  // Wait once here: a rounded texture takes two draws.
  if (fx_options->base.wait_timeline != NULL) {
    struct wlr_egl* egl = pass->buffer->renderer->egl;
    int sync_file_fd =
        wlr_drm_syncobj_timeline_export_sync_file(fx_options->base.wait_timeline, fx_options->base.wait_point);
    if (sync_file_fd < 0) {
      return;
    }

    EGLSyncKHR sync = wlr_egl_create_sync(egl, sync_file_fd);
    close(sync_file_fd);
    if (sync == EGL_NO_SYNC_KHR) {
      return;
    }

    bool ok = wlr_egl_wait_sync(egl, sync);
    wlr_egl_destroy_sync(egl, sync);
    if (!ok) {
      return;
    }
  }

  struct wlr_box dst_box;
  wlr_render_texture_options_get_dst_box(&fx_options->base, &dst_box);
  const struct wlr_box* clip_box = wlr_box_empty(fx_options->clip_box) ? &dst_box : fx_options->clip_box;
  const struct clipped_fregion* clipped_region = &fx_options->clipped_region;

  pixman_region32_t region;
  if (fx_options->base.clip) {
    pixman_region32_init(&region);
    pixman_region32_copy(&region, fx_options->base.clip);
  } else {
    pixman_region32_init_rect(&region, dst_box.x, dst_box.y, dst_box.width, dst_box.height);
  }
  const struct wlr_fbox* sampling_clip = &fx_options->sampling_clip_box;
  const bool has_sampling_clip = !wlr_fbox_empty(sampling_clip);
  // Pixels the clip covers in full. A fractional clip only partly covers those along its edges.
  struct wlr_box covered_box = *clip_box;
  if (has_sampling_clip) {
    const int left = (int)floor(sampling_clip->x);
    const int top = (int)floor(sampling_clip->y);
    const int right = (int)ceil(sampling_clip->x + sampling_clip->width);
    const int bottom = (int)ceil(sampling_clip->y + sampling_clip->height);
    pixman_region32_intersect_rect(&region, &region, left, top, right - left, bottom - top);
    covered_box.x = (int)ceil(sampling_clip->x);
    covered_box.y = (int)ceil(sampling_clip->y);
    covered_box.width = MAX(0, (int)floor(sampling_clip->x + sampling_clip->width) - covered_box.x);
    covered_box.height = MAX(0, (int)floor(sampling_clip->y + sampling_clip->height) - covered_box.y);
  } else if (!fx_corner_fradii_is_empty(&fx_options->corners)) {
    // Corner antialiasing extends outside the rounding rectangle. A corner
    // box inside a larger texture must still confine content to its raster edges.
    pixman_region32_intersect_rect(&region, &region, clip_box->x, clip_box->y, clip_box->width, clip_box->height);
  }
  apply_clip_region(&region, &clipped_region->area, &clipped_region->corners, clipped_region->inside);

  // Only the corners and fractional edges need the rounding shader. The rest is fully covered, so
  // it draws with the plain one, unblended when the texture is opaque.
  pixman_region32_t corner_region;
  pixman_region32_init(&corner_region);
  if (has_sampling_clip) {
    pixman_region32_t covered;
    pixman_region32_init_rect(&covered, covered_box.x, covered_box.y, covered_box.width, covered_box.height);
    pixman_region32_subtract(&corner_region, &region, &covered);
    pixman_region32_fini(&covered);
  }
  collect_corners(&corner_region, &region, &covered_box, &fx_options->corners);
  collect_corners(&corner_region, &region, &clipped_region->area, &clipped_region->corners);
  pixman_region32_subtract(&region, &region, &corner_region);

  if (!pixman_region32_empty(&region)) {
    struct fx_render_texture_options plain_options = *fx_options;
    plain_options.corners = (struct fx_corner_fradii){0};
    plain_options.clipped_region = (struct clipped_fregion){0};
    plain_options.sampling_clip_box = (struct wlr_fbox){0};
    draw_texture(pass, &plain_options, &region);
  }
  if (!pixman_region32_empty(&corner_region)) {
    draw_texture(pass, fx_options, &corner_region);
  }
  pixman_region32_fini(&corner_region);
  pixman_region32_fini(&region);
}

// Expands clip by the blur kernel and clamps it to the target. With no clip the
// fallback box bounds the damage, and with neither the whole target is damaged:
// a caller that has a dst box pays only for the kernel halo around it.
static void init_blur_damage_region(
    pixman_region32_t* damage, const pixman_region32_t* clip, const struct wlr_box* fallback, int padding, int width,
    int height
) {
  if (clip != NULL) {
    pixman_region32_init(damage);
    pixman_region32_copy(damage, clip);
  } else if (fallback != NULL) {
    pixman_region32_init_rect(damage, fallback->x, fallback->y, fallback->width, fallback->height);
  } else {
    pixman_region32_init_rect(damage, 0, 0, width, height);
  }
  wlr_region_expand(damage, damage, padding);
  pixman_region32_intersect_rect(damage, damage, 0, 0, width, height);
}

// Backdrop blur inside a captured group must see the scene beneath the group,
// plus already rendered siblings in every enclosing capture, not transparent
// scratch storage. Build that view without applying the pending parent effects.
static struct fx_framebuffer* animation_backdrop(
    struct fx_gles_render_pass* pass, const struct fx_render_blur_pass_options* fx_options, int padding,
    bool* out_leased
) {
  *out_leased = false;
  if (pass->animation_depth == 0) {
    return pass->buffer;
  }
  if (pass->animation_depth == 1
      && pass->group_depth == 0
      && pass->isolation_depth == 0
      && !pass->animation_has_draws[0]
      && pass->animation_boxes[0].x == 0
      && pass->animation_boxes[0].y == 0
      && pass->animation_boxes[0].width == pass->animation_parents[0]->buffer->width
      && pass->animation_boxes[0].height == pass->animation_parents[0]->buffer->height) {
    return pass->animation_parents[0];
  }
  struct fx_framebuffer* saved = pass->buffer;
  struct fx_framebuffer* target =
      acquire_scratch_buffer(pass, true, pass->buffer->buffer->width, pass->buffer->buffer->height);
  if (target == NULL) {
    return saved;
  }
  *out_leased = true;
  pixman_region32_t backdrop_clip;
  init_blur_damage_region(
      &backdrop_clip, fx_options->tex_options.base.clip, &fx_options->tex_options.base.dst_box, padding,
      target->buffer->width, target->buffer->height
  );
  const bool prev_suppress_capture = pass->suppress_capture_draws;
  pass->suppress_capture_draws = true;
  pass->buffer = target;
  fx_framebuffer_bind(target);
  for (unsigned i = pass->isolation_depth; i <= pass->animation_depth; i++) {
    if (i > pass->isolation_depth && !pass->animation_has_draws[i - 1]) {
      continue;
    }
    struct fx_framebuffer* layer = i == pass->animation_depth ? saved : pass->animation_parents[i];
    struct wlr_box layer_box = {.width = layer->buffer->width, .height = layer->buffer->height};
    for (unsigned j = i; j < pass->animation_depth; j++) {
      layer_box.x -= pass->animation_boxes[j].x;
      layer_box.y -= pass->animation_boxes[j].y;
    }
    const bool first = i == pass->isolation_depth;
    const bool covers_target = first
        && layer_box.x <= 0
        && layer_box.y <= 0
        && layer_box.x + layer_box.width >= target->buffer->width
        && layer_box.y + layer_box.height >= target->buffer->height;
    if (first && !covers_target) {
      const struct fx_render_rect_options clear_options = {
          .base = {
              .box = {.width = target->buffer->width, .height = target->buffer->height},
              .color = {0, 0, 0, 0},
              .clip = &backdrop_clip,
              .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
          },
      };
      fx_render_pass_add_rect(pass, &clear_options);
    }
    struct wlr_texture* texture = fx_texture_from_buffer(&target->renderer->wlr_renderer, layer->buffer);
    if (texture == NULL) {
      pass->animation_failed = true;
      continue;
    }
    fx_framebuffer_bind(target);
    struct wlr_render_texture_options options = {
        .texture = texture,
        .dst_box = layer_box,
        .clip = &backdrop_clip,
        .transfer_function =
            pass->has_color_transform ? WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR : WLR_COLOR_TRANSFER_FUNCTION_SRGB,
        .blend_mode = covers_target ? WLR_RENDER_BLEND_MODE_NONE : WLR_RENDER_BLEND_MODE_PREMULTIPLIED,
    };
    struct fx_render_texture_options fx_options_copy = fx_render_texture_options_default(&options);
    fx_render_pass_add_texture(pass, &fx_options_copy);
    wlr_texture_destroy(texture);
  }
  pixman_region32_fini(&backdrop_clip);
  pass->buffer = saved;
  pass->suppress_capture_draws = prev_suppress_capture;
  fx_framebuffer_bind(saved);
  return target;
}

void fx_render_pass_add_rect(struct fx_gles_render_pass* pass, const struct fx_render_rect_options* fx_options) {
  const struct wlr_render_rect_options* options = &fx_options->base;

  struct fx_renderer* renderer = pass->buffer->renderer;

  const struct wlr_render_color converted_color = pass_color(pass, &options->color);
  const struct wlr_render_color* color = &converted_color;
  struct wlr_box box;
  struct wlr_buffer* wlr_buffer = pass->buffer->buffer;
  wlr_render_rect_options_get_box(options, wlr_buffer, &box);

  const bool should_clip = clipped_fregion_is_valid(&fx_options->clipped_region);

  enum wlr_render_blend_mode blend_mode =
      (color->a == 1.0 && !should_clip) ? WLR_RENDER_BLEND_MODE_NONE : options->blend_mode;
  const bool use_fast_clear = blend_mode == WLR_RENDER_BLEND_MODE_NONE
      && // includes check for `should_clip`
      options->clip == NULL
      && box.x == 0
      && box.y == 0
      && box.width == wlr_buffer->width
      && box.height == wlr_buffer->height;

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f("Box (WxH, X, Y): %dx%d, %d, %d", box.width, box.height, box.x, box.y);
  TRACY_ZONE_TEXT_f("Color RGBA: %f, %f, %f, %f", color->r, color->g, color->b, color->a);
  TRACY_ZONE_TEXT_f("Use fast clear optimization: %d", use_fast_clear);

  push_fx_debug(renderer);
  if (use_fast_clear) {
    render_pass_mark_updated(pass, &box, NULL);
    glClearColor(color->r, color->g, color->b, color->a);
    glClear(GL_COLOR_BUFFER_BIT);
    renderer->stats.rect_pixels += (uint64_t)box.width * (uint64_t)box.height;
  } else {
    const struct wlr_box* clipped_region_box = &fx_options->clipped_region.area;
    const struct fx_corner_fradii* clipped_region_corners = &fx_options->clipped_region.corners;

    TRACY_ZONE_TEXT_f(
        "Clip Box (WxH, X, Y): %dx%d, %d, %d", clipped_region_box->width, clipped_region_box->height,
        clipped_region_box->x, clipped_region_box->y
    );
    TRACY_ZONE_TEXT_f(
        "Clip Box Corners (TL, TR, BL, BR): %f, %f, %f, %f", clipped_region_corners->top_left,
        clipped_region_corners->top_right, clipped_region_corners->bottom_left, clipped_region_corners->bottom_right
    );

    pixman_region32_t clip_region;
    if (options->clip) {
      pixman_region32_init(&clip_region);
      pixman_region32_copy(&clip_region, options->clip);
    } else {
      pixman_region32_init_rect(&clip_region, box.x, box.y, box.width, box.height);
    }

    apply_clip_region(&clip_region, clipped_region_box, clipped_region_corners, fx_options->clipped_region.inside);
    render_pass_mark_updated(pass, &box, &clip_region);

    setup_blending(blend_mode);
    struct quad_shader* shader = should_clip ? &renderer->shaders.quad_clip : &renderer->shaders.quad;
    glUseProgram(shader->program);
    set_proj_matrix(shader->proj, pass->projection_matrix, &box);
    glUniform4f(shader->color, color->r, color->g, color->b, color->a);
    if (should_clip) {
      glUniform2f(shader->effects.clip_size, clipped_region_box->width, clipped_region_box->height);
      glUniform1i(shader->effects.clip_inside, fx_options->clipped_region.inside);
      glUniform2f(shader->effects.clip_position, clipped_region_box->x, clipped_region_box->y);
      uniform_corner_radii_set(&shader->effects.clip_radius, clipped_region_corners);
      glUniform1i(shader->effects.corner_shape, renderer->corner_shape);
    }
    renderer->stats.rect_pixels += render(&box, &clip_region, shader->pos_attrib);

    pixman_region32_fini(&clip_region);
  }

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

void fx_render_pass_add_rect_grad(
    struct fx_gles_render_pass* pass, const struct fx_render_rect_grad_options* fx_options
) {
  const struct wlr_render_rect_options* options = &fx_options->base;

  struct fx_renderer* renderer = pass->buffer->renderer;

  if (renderer->shaders.quad_grad.max_len <= fx_options->gradient.count) {
    struct quad_grad_shader next = {0};
    if (!link_quad_grad_program(&next, fx_options->gradient.count + 1)) {
      wlr_log(
          WLR_ERROR, "Could not link quad gradient shader for max_len=%d; skipping gradient draw",
          fx_options->gradient.count + 1
      );
      return;
    }
    glDeleteProgram(renderer->shaders.quad_grad.program);
    renderer->shaders.quad_grad = next;
  }

  struct wlr_box box;
  struct wlr_buffer* wlr_buffer = pass->buffer->buffer;
  wlr_render_rect_options_get_box(options, wlr_buffer, &box);
  float* gradient_colors = pass_gradient_colors(pass, &fx_options->gradient);
  if (gradient_colors == NULL) {
    return;
  }
  render_pass_mark_updated(pass, &box, options->clip);

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f("Box (WxH, X, Y): %dx%d, %d, %d", box.width, box.height, box.x, box.y);
  TRACY_ZONE_TEXT_f("Gradient:");
  TRACY_ZONE_TEXT_f("\tNum Colors: %d", fx_options->gradient.count);
  TRACY_ZONE_TEXT_f("\tBlend: %d", fx_options->gradient.blend);
  TRACY_ZONE_TEXT_f("\tDegree: %f", fx_options->gradient.degree);
  TRACY_ZONE_TEXT_f(
      "\tType: %s",
      fx_options->gradient.linear == 1       ? "Linear"
          : fx_options->gradient.linear == 2 ? "Conic"
                                             : "Unknown"
  );
  TRACY_ZONE_TEXT_f("\tOrigin: %fx%f", fx_options->gradient.origin[0], fx_options->gradient.origin[1]);
  TRACY_ZONE_TEXT_f(
      "\tRange (WxH, X, Y): %dx%d, %d, %d", fx_options->gradient.range.width, fx_options->gradient.range.height,
      fx_options->gradient.range.x, fx_options->gradient.range.y
  );
  // TODO: Display Colors (not really sure how it works without a scene example...)
  push_fx_debug(renderer);

  setup_blending(options->blend_mode);

  struct quad_grad_shader shader = renderer->shaders.quad_grad;
  glUseProgram(shader.program);

  set_proj_matrix(shader.proj, pass->projection_matrix, &box);
  glUniform4fv(shader.colors, fx_options->gradient.count, gradient_colors);
  glUniform1i(shader.count, fx_options->gradient.count);
  glUniform2f(shader.size, fx_options->gradient.range.width, fx_options->gradient.range.height);
  glUniform1f(shader.degree, fx_options->gradient.degree);
  glUniform1f(shader.linear, fx_options->gradient.linear);
  glUniform1f(shader.blend, fx_options->gradient.blend);
  glUniform2f(shader.grad_box, fx_options->gradient.range.x, fx_options->gradient.range.y);
  glUniform2f(shader.origin, fx_options->gradient.origin[0], fx_options->gradient.origin[1]);

  render(&box, options->clip, shader.pos_attrib);
  if (gradient_colors != fx_options->gradient.colors) {
    free(gradient_colors);
  }

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

void fx_render_pass_add_rounded_rect(
    struct fx_gles_render_pass* pass, const struct fx_render_rounded_rect_options* fx_options
) {
  const struct wlr_render_rect_options* options = &fx_options->base;

  struct fx_renderer* renderer = pass->buffer->renderer;

  const struct wlr_render_color converted_color = pass_color(pass, &options->color);
  const struct wlr_render_color* color = &converted_color;
  struct wlr_box box;
  struct wlr_buffer* wlr_buffer = pass->buffer->buffer;
  wlr_render_rect_options_get_box(options, wlr_buffer, &box);

  pixman_region32_t clip_region;
  if (options->clip) {
    pixman_region32_init(&clip_region);
    pixman_region32_copy(&clip_region, options->clip);
  } else {
    pixman_region32_init_rect(&clip_region, box.x, box.y, box.width, box.height);
  }
  const struct wlr_box* clipped_region_box = &fx_options->clipped_region.area;
  const struct fx_corner_fradii* clipped_region_corners = &fx_options->clipped_region.corners;
  apply_clip_region(&clip_region, clipped_region_box, clipped_region_corners, fx_options->clipped_region.inside);
  render_pass_mark_updated(pass, &box, &clip_region);

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f("Box (WxH, X, Y): %dx%d, %d, %d", box.width, box.height, box.x, box.y);
  TRACY_ZONE_TEXT_f(
      "Clip Box (WxH, X, Y): %dx%d, %d, %d", clipped_region_box->width, clipped_region_box->height,
      clipped_region_box->x, clipped_region_box->y
  );
  TRACY_ZONE_TEXT_f(
      "Clip Box Corners (TL, TR, BL, BR): %f, %f, %f, %f", clipped_region_corners->top_left,
      clipped_region_corners->top_right, clipped_region_corners->bottom_left, clipped_region_corners->bottom_right
  );
  TRACY_ZONE_TEXT_f("Color RGBA: %f, %f, %f, %f", color->r, color->g, color->b, color->a);
  TRACY_ZONE_TEXT_f(
      "Corners (TL, TR, BL, BR): %f, %f, %f, %f", clipped_region_corners->top_left, clipped_region_corners->top_right,
      clipped_region_corners->bottom_left, clipped_region_corners->bottom_right
  );
  push_fx_debug(renderer);

  setup_blending(WLR_RENDER_BLEND_MODE_PREMULTIPLIED);

  struct quad_round_shader shader = renderer->shaders.quad_round;

  glUseProgram(shader.program);

  set_proj_matrix(shader.proj, pass->projection_matrix, &box);
  glUniform4f(shader.color, color->r, color->g, color->b, color->a);

  glUniform2f(shader.size, box.width, box.height);
  glUniform2f(shader.position, box.x, box.y);
  glUniform2f(shader.clip_size, clipped_region_box->width, clipped_region_box->height);
  glUniform1i(shader.clip_inside, fx_options->clipped_region.inside);
  glUniform2f(shader.clip_position, clipped_region_box->x, clipped_region_box->y);
  uniform_corner_radii_set(&shader.clip_radius, clipped_region_corners);

  struct fx_corner_fradii corners = fx_options->corners;
  uniform_corner_radii_set(&shader.radius, &corners);
  glUniform1i(shader.corner_shape, renderer->corner_shape);

  render(&box, &clip_region, renderer->shaders.quad_round.pos_attrib);
  pixman_region32_fini(&clip_region);

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

void fx_render_pass_add_border(struct fx_gles_render_pass* pass, const struct fx_render_border_options* options) {
  struct fx_renderer* renderer = pass->buffer->renderer;
  const struct wlr_render_color inner_color = pass_color(pass, &options->inner_color);
  const struct wlr_render_color outer_color = pass_color(pass, &options->outer_color);

  pixman_region32_t clip_region;
  if (options->clip != NULL) {
    pixman_region32_init(&clip_region);
    pixman_region32_copy(&clip_region, options->clip);
  } else {
    pixman_region32_init_rect(&clip_region, options->box.x, options->box.y, options->box.width, options->box.height);
  }
  const bool has_sampling_hole = !wlr_fbox_empty(&options->sampling_hole);
  const struct wlr_fbox hole = has_sampling_hole ? options->sampling_hole
                                                 : (struct wlr_fbox){
                                                       .x = options->clipped_region.area.x,
                                                       .y = options->clipped_region.area.y,
                                                       .width = options->clipped_region.area.width,
                                                       .height = options->clipped_region.area.height,
                                                   };
  struct wlr_box cpu_clip = options->clipped_region.area;
  if (has_sampling_hole) {
    const int left = (int)ceil(hole.x);
    const int top = (int)ceil(hole.y);
    const int right = (int)floor(hole.x + hole.width);
    const int bottom = (int)floor(hole.y + hole.height);
    cpu_clip = (struct wlr_box){
        .x = left,
        .y = top,
        .width = right > left ? right - left : 0,
        .height = bottom > top ? bottom - top : 0,
    };
  }
  // border_color_interior relies on both bars of this cross staying unpainted.
  apply_clip_region(&clip_region, &cpu_clip, &options->clipped_region.corners, false);
  render_pass_mark_updated(pass, &options->box, &clip_region);

  TRACY_BOTH_ZONES_START(renderer);
  push_fx_debug(renderer);
  setup_blending(WLR_RENDER_BLEND_MODE_PREMULTIPLIED);

  struct border_shader shader = renderer->shaders.border;
  glUseProgram(shader.program);
  set_proj_matrix(shader.proj, pass->projection_matrix, &options->box);
  glUniform4f(shader.color, outer_color.r, outer_color.g, outer_color.b, outer_color.a);
  glUniform4f(shader.inner_color, inner_color.r, inner_color.g, inner_color.b, inner_color.a);
  glUniform2f(shader.clip_size, hole.width, hole.height);
  glUniform2f(shader.clip_position, hole.x, hole.y);
  uniform_corner_radii_set(&shader.inner_radius, &options->clipped_region.corners);
  uniform_corner_radii_set(&shader.seam_radius, &options->seam_corners);
  uniform_corner_radii_set(&shader.outer_radius, &options->outer_corners);
  glUniform1i(shader.corner_shape, renderer->corner_shape);
  glUniform1f(shader.inner_width, options->inner_width);
  glUniform1f(shader.outer_width, options->outer_width);

  render(&options->box, &clip_region, shader.pos_attrib);
  pixman_region32_fini(&clip_region);
  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

void fx_render_pass_add_rounded_rect_grad(
    struct fx_gles_render_pass* pass, const struct fx_render_rounded_rect_grad_options* fx_options
) {
  const struct wlr_render_rect_options* options = &fx_options->base;

  struct fx_renderer* renderer = pass->buffer->renderer;

  if (renderer->shaders.quad_grad_round.max_len <= fx_options->gradient.count) {
    glDeleteProgram(renderer->shaders.quad_grad_round.program);
    if (!link_quad_grad_round_program(&renderer->shaders.quad_grad_round, fx_options->gradient.count + 1)) {
      wlr_log(
          WLR_ERROR, "Could not link quad shader after updating max_len to %d. Aborting renderer",
          fx_options->gradient.count + 1
      );
      abort();
    }
  }

  struct wlr_box box;
  struct wlr_buffer* wlr_buffer = pass->buffer->buffer;
  wlr_render_rect_options_get_box(options, wlr_buffer, &box);
  float* gradient_colors = pass_gradient_colors(pass, &fx_options->gradient);
  if (gradient_colors == NULL) {
    return;
  }
  render_pass_mark_updated(pass, &box, options->clip);

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f("Box (WxH, X, Y): %dx%d, %d, %d", box.width, box.height, box.x, box.y);
  TRACY_ZONE_TEXT_f(
      "Corners (TL, TR, BL, BR): %f, %f, %f, %f", fx_options->corners.top_left, fx_options->corners.top_right,
      fx_options->corners.bottom_left, fx_options->corners.bottom_right
  );
  TRACY_ZONE_TEXT_f("Gradient:");
  TRACY_ZONE_TEXT_f("\tNum Colors: %d", fx_options->gradient.count);
  TRACY_ZONE_TEXT_f("\tBlend: %d", fx_options->gradient.blend);
  TRACY_ZONE_TEXT_f("\tDegree: %f", fx_options->gradient.degree);
  TRACY_ZONE_TEXT_f(
      "\tType: %s",
      fx_options->gradient.linear == 1       ? "Linear"
          : fx_options->gradient.linear == 2 ? "Conic"
                                             : "Unknown"
  );
  TRACY_ZONE_TEXT_f("\tOrigin: %fx%f", fx_options->gradient.origin[0], fx_options->gradient.origin[1]);
  TRACY_ZONE_TEXT_f(
      "\tRange (WxH, X, Y): %dx%d, %d, %d", fx_options->gradient.range.width, fx_options->gradient.range.height,
      fx_options->gradient.range.x, fx_options->gradient.range.y
  );
  // TODO: Display Colors (not really sure how it works without a scene example...)
  push_fx_debug(renderer);

  setup_blending(WLR_RENDER_BLEND_MODE_PREMULTIPLIED);

  struct quad_grad_round_shader shader = renderer->shaders.quad_grad_round;
  glUseProgram(shader.program);

  set_proj_matrix(shader.proj, pass->projection_matrix, &box);

  glUniform2f(shader.size, box.width, box.height);
  glUniform2f(shader.position, box.x, box.y);

  glUniform4fv(shader.colors, fx_options->gradient.count, gradient_colors);
  glUniform1i(shader.count, fx_options->gradient.count);
  glUniform2f(shader.grad_size, fx_options->gradient.range.width, fx_options->gradient.range.height);
  glUniform1f(shader.degree, fx_options->gradient.degree);
  glUniform1f(shader.linear, fx_options->gradient.linear);
  glUniform1f(shader.blend, fx_options->gradient.blend);
  glUniform2f(shader.grad_box, fx_options->gradient.range.x, fx_options->gradient.range.y);
  glUniform2f(shader.origin, fx_options->gradient.origin[0], fx_options->gradient.origin[1]);

  struct fx_corner_fradii corners = fx_options->corners;
  uniform_corner_radii_set(&shader.radius, &corners);
  glUniform1i(shader.corner_shape, renderer->corner_shape);

  render(&box, options->clip, shader.pos_attrib);
  if (gradient_colors != fx_options->gradient.colors) {
    free(gradient_colors);
  }

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

void fx_render_pass_add_box_shadow(
    struct fx_gles_render_pass* pass, const struct fx_render_box_shadow_options* options
) {
  struct fx_renderer* renderer = pass->buffer->renderer;

  struct wlr_box box = options->box;
  assert(box.width > 0 && box.height > 0);

  pixman_region32_t clip_region;
  if (options->clip) {
    pixman_region32_init(&clip_region);
    pixman_region32_copy(&clip_region, options->clip);
  } else {
    pixman_region32_init_rect(&clip_region, box.x, box.y, box.width, box.height);
  }
  const struct wlr_box clipped_region_box = options->clipped_region.area;
  struct fx_corner_fradii clipped_region_corners = options->clipped_region.corners;
  const float outset = options->clip_outset;
  const struct wlr_fbox shader_clip = {
      .x = clipped_region_box.x - outset,
      .y = clipped_region_box.y - outset,
      .width = clipped_region_box.width + 2 * outset,
      .height = clipped_region_box.height + 2 * outset,
  };
  // Only discard pixels wholly inside the shader's antialiased cutout.
  struct wlr_box cpu_clip = {
      .x = ceilf(shader_clip.x + 0.5F),
      .y = ceilf(shader_clip.y + 0.5F),
  };
  cpu_clip.width = floorf(shader_clip.x + shader_clip.width - 0.5F) - cpu_clip.x;
  cpu_clip.height = floorf(shader_clip.y + shader_clip.height - 0.5F) - cpu_clip.y;
  if (options->clipped_region.inside) {
    cpu_clip = clipped_region_box;
  }
  if (!wlr_box_empty(&clipped_region_box)) {
    apply_clip_region(&clip_region, &cpu_clip, &clipped_region_corners, options->clipped_region.inside);
  }
  render_pass_mark_updated(pass, &box, &clip_region);

  TRACY_BOTH_ZONES_START(renderer);
  TRACY_ZONE_TEXT_f("Box (WxH, X, Y): %dx%d, %d, %d", box.width, box.height, box.x, box.y);
  TRACY_ZONE_TEXT_f(
      "Clip Box (WxH, X, Y): %dx%d, %d, %d", clipped_region_box.width, clipped_region_box.height, clipped_region_box.x,
      clipped_region_box.y
  );
  TRACY_ZONE_TEXT_f(
      "Clip Box Corners (TL, TR, BL, BR): %f, %f, %f, %f", clipped_region_corners.top_left,
      clipped_region_corners.top_right, clipped_region_corners.bottom_left, clipped_region_corners.bottom_right
  );
  TRACY_ZONE_TEXT_f("Shadow Options:");
  TRACY_ZONE_TEXT_f(
      "\tColor RGBA: %f, %f, %f, %f", options->color.r, options->color.g, options->color.b, options->color.a
  );
  TRACY_ZONE_TEXT_f("\tBlur Sigma: %f", options->blur_sigma);
  push_fx_debug(renderer);

  // blending will practically always be needed (unless we have a madman
  // who uses opaque shadows with zero sigma), so just enable it
  setup_blending(WLR_RENDER_BLEND_MODE_PREMULTIPLIED);
  // The shader emits straight alpha, so the colour channels scale the source
  // by it, but the alpha channel must land as an ordinary "over": scaling it
  // too leaves 1 - a + a^2 on an opaque destination, and the output transform
  // unpremultiplies by that alpha (dark shadows under a staged mapping).
  glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

  glUseProgram(renderer->shaders.box_shadow.program);

  const struct wlr_render_color converted_color = pass_color(pass, &options->color);
  const struct wlr_render_color* color = &converted_color;
  set_proj_matrix(renderer->shaders.box_shadow.proj, pass->projection_matrix, &box);
  glUniform4f(renderer->shaders.box_shadow.color, color->r, color->g, color->b, color->a);
  glUniform1f(renderer->shaders.box_shadow.blur_sigma, options->blur_sigma);
  const bool has_cutout = !wlr_box_empty(&clipped_region_box);
  glUniform2f(
      renderer->shaders.box_shadow.size, has_cutout ? shader_clip.width : box.width - 2 * options->blur_sigma,
      has_cutout ? shader_clip.height : box.height - 2 * options->blur_sigma
  );
  glUniform2f(
      renderer->shaders.box_shadow.position,
      has_cutout ? shader_clip.x + options->offset_x : box.x + options->blur_sigma,
      has_cutout ? shader_clip.y + options->offset_y : box.y + options->blur_sigma
  );
  glUniform1f(renderer->shaders.box_shadow.corner_radius, options->corner_radius);

  uniform_corner_radii_set(&renderer->shaders.box_shadow.clip_radius, &clipped_region_corners);
  glUniform1i(renderer->shaders.box_shadow.corner_shape, renderer->corner_shape);

  glUniform2f(renderer->shaders.box_shadow.clip_position, shader_clip.x, shader_clip.y);
  glUniform2f(renderer->shaders.box_shadow.clip_size, shader_clip.width, shader_clip.height);
  glUniform1i(renderer->shaders.box_shadow.clip_inside, options->clipped_region.inside);

  render(&box, &clip_region, renderer->shaders.box_shadow.pos_attrib);
  pixman_region32_fini(&clip_region);

  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

struct temp_viewport {
  bool active;
  int saved_w;
  int saved_h;
  float saved_projection[9];
};

static struct temp_viewport temp_viewport_begin(struct fx_gles_render_pass* pass, int width, int height) {
  struct temp_viewport vp = {
      .saved_w = pass->buffer->buffer->width,
      .saved_h = pass->buffer->buffer->height,
  };
  // When the destination fits inside the current viewport, pass->projection_matrix
  // maps pixel coords identically without churning GL viewport state.
  if (width > vp.saved_w || height > vp.saved_h) {
    vp.active = true;
    memcpy(vp.saved_projection, pass->projection_matrix, sizeof(vp.saved_projection));
    matrix_projection(pass->projection_matrix, width, height, WL_OUTPUT_TRANSFORM_FLIPPED_180);
    glViewport(0, 0, width, height);
  }
  return vp;
}

static void temp_viewport_end(struct fx_gles_render_pass* pass, const struct temp_viewport* vp) {
  if (!vp->active) {
    return;
  }
  memcpy(pass->projection_matrix, vp->saved_projection, sizeof(vp->saved_projection));
  glViewport(0, 0, vp->saved_w, vp->saved_h);
}

// Renders one blur pass for the damaged clip into dst_buffer and advances
// fx_options->current_buffer. full_bounds is the unscaled source size divided
// by sample_divisor / dst_divisor.
static void render_blur_segments(
    struct fx_gles_render_pass* pass, struct fx_render_blur_pass_options* fx_options, struct blur_shader* blur_shader,
    struct blur2_with_effects_shader* blur_with_effects_shader, int sample_divisor, int dst_divisor,
    const struct wlr_box* full_bounds, struct fx_framebuffer* dst_buffer
) {
  struct fx_render_texture_options* tex_options = &fx_options->tex_options;
  struct wlr_render_texture_options* options = &tex_options->base;
  struct fx_renderer* renderer = pass->buffer->renderer;
  struct blur_data* blur_data = fx_options->blur_data;

  TRACY_BOTH_ZONES_START(renderer);
  push_fx_debug(renderer);

  fx_framebuffer_bind(dst_buffer);
  const int dst_w = blur_level_dim(full_bounds->width, dst_divisor);
  const int dst_h = blur_level_dim(full_bounds->height, dst_divisor);
  const struct temp_viewport vp = temp_viewport_begin(pass, dst_w, dst_h);

  options->texture = fx_texture_from_buffer(&renderer->wlr_renderer, fx_options->current_buffer->buffer);
  struct fx_texture* texture = fx_get_texture(options->texture);

  /*
   * Render
   */

  const struct wlr_box dst_box = {.width = dst_w, .height = dst_h};
  const struct wlr_fbox src_fbox = {
      .width = (double)dst_w / options->texture->width,
      .height = (double)dst_h / options->texture->height,
  };

  glDisable(GL_BLEND);
  glDisable(GL_STENCIL_TEST);

  struct blur_shader* shader = blur_shader;
  if (blur_with_effects_shader && blur_data_should_parameters_blur_effects(blur_data)) {
    shader = &blur_with_effects_shader->base;

    glUseProgram(shader->program);

    glUniform1f(blur_with_effects_shader->noise, blur_data->noise);
    glUniform1f(blur_with_effects_shader->brightness, blur_data->brightness);
    glUniform1f(blur_with_effects_shader->contrast, blur_data->contrast);
    glUniform1f(blur_with_effects_shader->saturation, blur_data->saturation);
    glUniform1i(blur_with_effects_shader->linear, linear_sdr_tf(pass));
  } else {
    glUseProgram(shader->program);
  }

  glActiveTexture(GL_TEXTURE0);
  glBindTexture(texture->target, texture->tex);

  switch (options->filter_mode) {
  case WLR_SCALE_FILTER_BILINEAR:
    glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    break;
  case WLR_SCALE_FILTER_NEAREST:
    abort();
  }

  glUniform1i(shader->tex, 0);
  glUniform1f(shader->radius, blur_data->radius);
  // Reduced blur levels occupy the top-left of their buffer. Clamp to that
  // level's edge texels so the kernel never samples padding past it.
  const int sample_width = blur_level_dim(full_bounds->width, sample_divisor);
  const int sample_height = blur_level_dim(full_bounds->height, sample_divisor);
  glUniform4f(
      shader->sample_bounds, 0.5F / options->texture->width, 0.5F / options->texture->height,
      (sample_width - 0.5F) / options->texture->width, (sample_height - 0.5F) / options->texture->height
  );

  if (shader == &renderer->shaders.blur1) {
    glUniform2f(shader->halfpixel, 0.5F / (options->texture->width / 2.0F), 0.5F / (options->texture->height / 2.0F));
  } else {
    glUniform2f(shader->halfpixel, 0.5F / (options->texture->width * 2.0F), 0.5F / (options->texture->height * 2.0F));
  }

  set_proj_matrix(shader->proj, pass->projection_matrix, &dst_box);
  set_tex_matrix(shader->tex_proj, options->transform, &src_fbox);

  render(&dst_box, options->clip, shader->pos_attrib);

  glBindTexture(texture->target, 0);
  temp_viewport_end(pass, &vp);
  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;

  wlr_texture_destroy(options->texture);

  fx_options->current_buffer = dst_buffer;
}

// Blurs the fx_options current_buffer content and returns a leased scratch
// framebuffer (caller must release via fx_scratch_release), or NULL when the
// blur parameters reach 0. When skip_final_upsample is true, the returned
// framebuffer holds the half-resolution level and the caller performs the final
// upsample; final_upsample (when non-NULL) receives strength-adjusted parameters.
// A non-NULL cached_level is a half-resolution level kept from an earlier blur
// of the same backdrop: the downsample and the upsamples above it are skipped,
// and with skip_final_upsample the level itself is returned, not leased.
static struct fx_framebuffer* get_main_buffer_blur(
    struct fx_gles_render_pass* pass, struct fx_render_blur_pass_options* fx_options, bool skip_final_upsample,
    struct blur_data* final_upsample, struct fx_framebuffer* cached_level
) {
  if (pass->fx_offscreen_buffers == NULL) {
    wlr_log(WLR_ERROR, "FX Pass offscreen buffers not initialized. Skipping getting blur...");
    return NULL;
  }

  struct fx_render_blur_pass_options local_options = *fx_options;
  fx_options = &local_options;

  struct fx_renderer* renderer = pass->buffer->renderer;
  struct wlr_box buffer_bounds = {
      0, 0, fx_options->current_buffer->buffer->width, fx_options->current_buffer->buffer->height
  };

  // We don't want to affect the reference blur_data
  struct blur_data blur_data = blur_data_apply_strength(fx_options->blur_data, fx_options->blur_strength);
  if (fx_options->blur_strength <= 0 || !is_scene_blur_enabled(&blur_data)) {
    return NULL;
  }
  fx_options->blur_data = &blur_data;

  struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  const int half_w = blur_level_dim(buffer_bounds.width, 2);
  const int half_h = blur_level_dim(buffer_bounds.height, 2);
  const bool need_half = cached_level == NULL;
  const bool need_swapped = cached_level == NULL && blur_data.num_passes > 1;
  const int swap_w = blur_level_dim(buffer_bounds.width, 4);
  const int swap_h = blur_level_dim(buffer_bounds.height, 4);
  struct fx_framebuffer* half_buf = need_half ? acquire_scratch_buffer(pass, true, half_w, half_h) : NULL;
  struct fx_framebuffer* swap_buf = need_swapped ? acquire_scratch_buffer(pass, true, swap_w, swap_h) : NULL;
  struct fx_framebuffer* full_buf =
      !skip_final_upsample ? acquire_scratch_buffer(pass, true, buffer_bounds.width, buffer_bounds.height) : NULL;
  if ((need_half && half_buf == NULL)
      || (need_swapped && swap_buf == NULL)
      || (!skip_final_upsample && full_buf == NULL)) {
    fx_scratch_release(fbos, half_buf);
    fx_scratch_release(fbos, swap_buf);
    fx_scratch_release(fbos, full_buf);
    return NULL;
  }

  // The clip and current buffer are already in physical render-target
  // coordinates. The incoming transform belongs to the optional surface mask
  // and must not rotate either the full-framebuffer samples or their damage.
  fx_options->tex_options.base.transform = WL_OUTPUT_TRANSFORM_NORMAL;

  pixman_region32_t damage;
  init_blur_damage_region(
      &damage, fx_options->tex_options.base.clip, NULL, blur_data_calc_size(&blur_data), buffer_bounds.width,
      buffer_bounds.height
  );

  // damage region will be scaled, make a temp
  pixman_region32_t scaled_damage;
  pixman_region32_init(&scaled_damage);

  fx_options->tex_options.base.src_box = (struct wlr_fbox){
      0,
      0,
      buffer_bounds.width,
      buffer_bounds.height,
  };
  fx_options->tex_options.base.dst_box = buffer_bounds;
  // Clip the blur to the damage
  fx_options->tex_options.base.clip = &scaled_damage;
  // Artifacts with NEAREST filter
  fx_options->tex_options.base.filter_mode = WLR_SCALE_FILTER_BILINEAR;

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
      "Corners (TL, TR, BL, BR): %f, %f, %f, %f", fx_options->corners.top_left, fx_options->corners.top_right,
      fx_options->corners.bottom_left, fx_options->corners.bottom_right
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

  if (cached_level != NULL) {
    fx_options->current_buffer = cached_level;
  }

  // Downscale
  for (int i = 0; cached_level == NULL && i < blur_data.num_passes; ++i) {
    wlr_region_scale(&scaled_damage, &damage, 1.0F / (1 << (i + 1)));
    struct fx_framebuffer* dst = fx_options->current_buffer == half_buf ? swap_buf : half_buf;
    render_blur_segments(pass, fx_options, &renderer->shaders.blur1, NULL, 1 << i, 1 << (i + 1), &buffer_bounds, dst);
  }

  // Upscale
  const int last_upsample = skip_final_upsample ? 1 : 0;
  const int first_upsample = cached_level != NULL ? 0 : blur_data.num_passes - 1;
  for (int i = first_upsample; i >= last_upsample; --i) {
    // when upsampling we make the region twice as big; the final pass also applies the blur effects
    wlr_region_scale(&scaled_damage, &damage, 1.0F / (1 << i));
    struct fx_framebuffer* dst = i == 0 ? full_buf : (fx_options->current_buffer == half_buf ? swap_buf : half_buf);
    render_blur_segments(
        pass, fx_options, &renderer->shaders.blur2, i == 0 ? &renderer->shaders.blur2_with_effects : NULL, 1 << (i + 1),
        1 << i, &buffer_bounds, dst
    );
  }
  if (final_upsample != NULL) {
    *final_upsample = blur_data;
  }

  pixman_region32_fini(&scaled_damage);

  pixman_region32_fini(&damage);

  // Bind back to the default buffer
  fx_framebuffer_bind(pass->buffer);

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;

  struct fx_framebuffer* result = fx_options->current_buffer;
  if (half_buf != result) {
    fx_scratch_release(fbos, half_buf);
  }
  if (swap_buf != result) {
    fx_scratch_release(fbos, swap_buf);
  }
  if (full_buf != result) {
    fx_scratch_release(fbos, full_buf);
  }
  return result;
}

static bool offscreen_buffer_matches(
    const struct fx_gles_render_pass* pass, const struct fx_framebuffer* buffer, int width, int height
) {
  return buffer != NULL
      && buffer->buffer->width == width
      && buffer->buffer->height == height
      && buffer->drm_format == offscreen_buffer_format(pass, false);
}

static void output_target_size(const struct fx_gles_render_pass* pass, int* out_w, int* out_h) {
  const struct fx_framebuffer* target = pass->output_buffer != NULL ? pass->output_buffer : pass->buffer;
  *out_w = target->buffer->width;
  *out_h = target->buffer->height;
}

static bool optimized_blur_target_offset(const struct fx_gles_render_pass* pass, int* out_x, int* out_y) {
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
  output_target_size(pass, &out_w, &out_h);
  if (pass->animation_depth == 0 && (pass->buffer->buffer->width != out_w || pass->buffer->buffer->height != out_h)) {
    return false;
  }
  *out_x = ox;
  *out_y = oy;
  return true;
}

static bool optimized_blur_target_aligned(const struct fx_gles_render_pass* pass) {
  int ox, oy;
  if (!optimized_blur_target_offset(pass, &ox, &oy) || ox != 0 || oy != 0) {
    return false;
  }
  int out_w, out_h;
  output_target_size(pass, &out_w, &out_h);
  return pass->buffer->buffer->width == out_w && pass->buffer->buffer->height == out_h;
}

static bool optimized_buffers_fit(const struct fx_gles_render_pass* pass, const struct fx_offscreen_buffers* fbos) {
  int width, height;
  output_target_size(pass, &width, &height);
  return offscreen_buffer_matches(
             pass, fbos->optimized_blur_buffer, blur_level_dim(width, 2), blur_level_dim(height, 2)
         )
      && fbos->optimized_blur_source_width == width
      && fbos->optimized_blur_source_height == height;
}

// True when fx_render_pass_add_texture would draw the full-resolution blur
// level with nothing beyond the alpha, corners, clipped region and blending
// that render_blur_composite reproduces.
static bool
blur_composite_is_copy(const struct fx_gles_render_pass* pass, const struct fx_render_texture_options* options) {
  const struct wlr_render_texture_options* base = &options->base;
  struct wlr_color_primaries srgb;
  wlr_color_primaries_from_named(&srgb, WLR_COLOR_NAMED_PRIMARIES_SRGB);
  return !pass->buffer->renderer->split_blur_composite_for_test
      && options->discard_transparent <= 0.0F
      && wlr_fbox_empty(&options->sample_box)
      && base->wait_timeline == NULL
      && (pass->has_color_transform
          || base->transfer_function == 0
          || base->transfer_function == WLR_COLOR_TRANSFER_FUNCTION_SRGB)
      && (base->primaries == NULL || color_primaries_equal(base->primaries, &srgb))
      && (base->luminance_multiplier == NULL || *base->luminance_multiplier == 1.0F);
}

static void shell_color(const struct fx_gles_render_pass* pass, GLint uniform, const float color[4]) {
  float rgba[4] = {0, 0, 0, color[3]};
  for (int i = 0; i < 3; ++i) {
    rgba[i] = (pass->has_color_transform ? sdr_to_linear(pass, color[i]) : color[i]) * color[3];
  }
  glUniform4fv(uniform, 1, rgba);
}

static void render_shell(
    struct fx_gles_render_pass* pass, const struct fx_render_blur_pass_options* options,
    const struct shell_composite_shader* shader, const struct wlr_box* dst, const pixman_region32_t* clip
) {
  const struct fx_shell_material* m = options->shell;
  const struct wlr_box box = options->tex_options.base.dst_box;
  const GLint attrib = shader->composite.blur.base.pos_attrib;
  const int edge = m->tile_count ? 0 : m->edge;
  const bool vertical = edge >= 2;
  const bool reverse = edge == 1 || edge == 3;
  const bool swap = vertical != (bool)(options->shell_transform & WL_OUTPUT_TRANSFORM_90);
  const int width = swap ? box.height : box.width;
  const int height = swap ? box.width : box.height;

  // Map buffer pixel centers back to the output, then orient the host like a top bar.
  struct wlr_box basis[] = {{0}, {.x = 1}, {.y = 1}};
  float local[9] = {0};
  for (int i = 0; i < 3; i++) {
    struct wlr_box* b = &basis[i];
    wlr_box_transform(b, b, options->shell_transform, box.width, box.height);
    const float x = vertical ? b->y : b->x;
    const float y = vertical ? b->x : b->y;
    int col = i == 0 ? 6 : 3 * (i - 1);
    local[col] = x - local[6];
    local[col + 1] = (reverse ? height - y : y) - local[7];
  }
  local[6] -= box.x * local[0] + box.y * local[3];
  local[7] -= box.x * local[1] + box.y * local[4];
  local[8] = 1;
  glUniformMatrix3fv(shader->local, 1, GL_FALSE, local);
  const float shadow[4] = {m->shadow_color[0], m->shadow_color[1], m->shadow_color[2], m->shadow_alpha};
  shell_color(pass, shader->shadow_color, shadow);
  shell_color(pass, shader->tint, m->tint);
  shell_color(pass, shader->outline, m->border);

  if (m->tile_count) {
    const enum wl_output_transform inverse = wlr_output_transform_invert(options->shell_transform);
    glUniform1i(shader->shell_mask, 1);
    glActiveTexture(GL_TEXTURE1);
    for (size_t i = 0; i < m->tile_count; i++) {
      const struct fx_shell_tile* tile = &m->tiles[i];
      const struct wlr_box* b = &tile->box;
      struct wlr_box bounds;
      wlr_box_transform(&bounds, b, inverse, width, height);
      pixman_region32_t region;
      pixman_region32_init_rect(&region, bounds.x + box.x, bounds.y + box.y, bounds.width, bounds.height);
      if (clip && !pixman_region32_intersect(&region, &region, clip)) {
        pixman_region32_fini(&region);
        pass->animation_failed = true;
        pass->require_animation_success = true;
        break;
      }
      if (!pixman_region32_empty(&region)) {
        const struct fx_texture* texture = fx_get_texture(tile->texture);
        glBindTexture(GL_TEXTURE_2D, texture->tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glUniform4f(shader->mask_box, b->x, b->y, b->width, b->height);
        // Keep the projection and backdrop coordinates continuous across tile boundaries.
        render(dst, &region, attrib);
      }
      pixman_region32_fini(&region);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    return;
  }

  glUniform1i(shader->shell_mask, 0);
  glUniform4f(shader->mask_box, 0, 0, 0, 0);
  glUniform2f(shader->extent, width, height);
  const float s = options->shell_scale;
  const float x = (vertical ? m->y : m->x) * s;
  const float y = (vertical ? m->x : m->y) * s;
  // Match scale_output_box when effective resolution truncates the final physical pixel.
  const bool right = m->x + m->width == options->shell_width;
  const bool bottom = m->y + m->height == options->shell_height;
  const float w = (vertical ? bottom : right) ? width - x : (vertical ? m->height : m->width) * s;
  const float h = (vertical ? right : bottom) ? height - y : (vertical ? m->width : m->height) * s;
  const float top = reverse ? height - y - h : y;
  glUniform4f(shader->bar, x, top, x + w, top + h);
  glUniform4f(shader->card, m->panel_start * s, m->panel_end * s, m->depth * s, m->panel_radius * s);
  static const int order[4][4] = {{0, 1, 2, 3}, {3, 2, 1, 0}, {0, 3, 2, 1}, {1, 2, 3, 0}};
  const int* corners = order[(vertical ? 2 : 0) + reverse];
  float radii[4];
  const float limit = 0.5f * fminf(w, h);
  for (int i = 0; i < 4; ++i) {
    const float r = (m->detached ? m->radius : m->corners[corners[i]]) * s;
    radii[i] = fmaxf(-limit, fminf(limit, r));
  }
  glUniform4fv(shader->radii, 1, radii);
  glUniform3f(shader->style, m->frame * s, m->border_width * s, m->detached ? top + m->reveal * s : height);
  // Hosts keep the compound kernel even when closed, so a reveal damages only the panel neighborhood.
  glUniform4f(
      shader->shadow, (vertical ? m->shadow_y : m->shadow_x) * s,
      (vertical ? m->shadow_x : m->shadow_y) * (reverse ? -s : s), m->shadow_softness * s, m->detached
  );
  glUniform1i(shader->corner_shape, 1); // The shell silhouette uses circular arcs.
  render(dst, clip, attrib);
}

static void render_shell_fill(struct fx_gles_render_pass* pass, const struct fx_render_blur_pass_options* options) {
  const struct shell_composite_shader* shader = &pass->buffer->renderer->shaders.shell_fill;
  const struct blur_shader* base = &shader->composite.blur.base;
  const struct wlr_render_texture_options* tex = &options->tex_options.base;
  setup_blending(tex->blend_mode);
  glUseProgram(base->program);
  glUniform1f(shader->composite.alpha, wlr_render_texture_options_get_alpha(tex));
  set_proj_matrix(base->proj, pass->projection_matrix, &tex->dst_box);
  render_pass_mark_updated(pass, &tex->dst_box, tex->clip);
  render_shell(pass, options, shader, &tex->dst_box, tex->clip);
}

// Draws the final blur upsample from the half-resolution level straight into
// the pass target, with what fx_render_pass_add_texture would apply when
// compositing the full-resolution level: alpha, corners, clipped region,
// blending and the clip.
static void render_blur_composite(
    struct fx_gles_render_pass* pass, struct fx_render_blur_pass_options* fx_options, struct fx_framebuffer* level,
    struct fx_texture* texture, struct blur_data* blur_data, int source_width, int source_height, int offset_x,
    int offset_y
) {
  const struct fx_render_texture_options* tex_options = &fx_options->tex_options;
  const struct wlr_render_texture_options* options = &tex_options->base;
  struct fx_renderer* renderer = pass->buffer->renderer;

  const bool effects = fx_options->shell != NULL || blur_data_should_parameters_blur_effects(blur_data);
  const bool corners =
      !fx_corner_fradii_is_empty(&tex_options->corners) || clipped_fregion_is_valid(&fx_options->clipped_region);
  struct blur2_composite_shader* shader = fx_options->shell != NULL ? &renderer->shaders.shell_blur.composite
      : effects ? (corners ? &renderer->shaders.blur2_with_effects_composite_corners
                           : &renderer->shaders.blur2_with_effects_composite)
                : (corners ? &renderer->shaders.blur2_composite_corners : &renderer->shaders.blur2_composite);

  const int width = pass->buffer->buffer->width;
  const int height = pass->buffer->buffer->height;
  const int level_width = level->buffer->width;
  const int level_height = level->buffer->height;
  const struct wlr_box dst_box = {.width = width, .height = height};
  const struct wlr_box* clip_box = wlr_box_empty(tex_options->clip_box) ? &dst_box : tex_options->clip_box;

  TRACY_BOTH_ZONES_START(renderer);
  push_fx_debug(renderer);

  setup_blending(options->blend_mode);

  pixman_region32_t clip_region;
  if (options->clip) {
    pixman_region32_init(&clip_region);
    pixman_region32_copy(&clip_region, options->clip);
  } else {
    pixman_region32_init_rect(&clip_region, dst_box.x, dst_box.y, dst_box.width, dst_box.height);
  }
  const struct wlr_box clipped_region_box = fx_options->clipped_region.area;
  struct fx_corner_fradii clipped_region_corners = fx_options->clipped_region.corners;
  apply_clip_region(&clip_region, &clipped_region_box, &clipped_region_corners, fx_options->clipped_region.inside);
  render_pass_mark_updated(pass, &dst_box, &clip_region);

  struct blur_shader* blur = &shader->blur.base;
  glUseProgram(blur->program);

  glActiveTexture(GL_TEXTURE0);
  glBindTexture(texture->target, texture->tex);
  glTexParameteri(texture->target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(texture->target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

  glUniform1i(blur->tex, 0);
  glUniform1f(blur->radius, blur_data->radius);
  const int sample_width = blur_level_dim(source_width, 2);
  const int sample_height = blur_level_dim(source_height, 2);
  glUniform4f(
      blur->sample_bounds, 0.5F / level_width, 0.5F / level_height, (sample_width - 0.5F) / level_width,
      (sample_height - 0.5F) / level_height
  );
  glUniform2f(blur->halfpixel, 0.5F / (level_width * 2.0F), 0.5F / (level_height * 2.0F));
  if (effects) {
    glUniform1f(shader->blur.noise, blur_data->noise);
    glUniform1f(shader->blur.brightness, blur_data->brightness);
    glUniform1f(shader->blur.contrast, blur_data->contrast);
    glUniform1f(shader->blur.saturation, blur_data->saturation);
    glUniform1i(shader->blur.linear, linear_sdr_tf(pass));
  }

  bind_region_mask(tex_options, shader->has_region_mask, shader->region_mask, shader->region_mask_matrix);
  glUniform1f(shader->alpha, wlr_render_texture_options_get_alpha(options));
  // The full-resolution level would share the half-resolution level's format.
  glUniform1i(shader->clamp_level, level->drm_format != DRM_FORMAT_ABGR16161616F);
  if (fx_options->shell == NULL && corners) {
    glUniform2f(shader->corners.size, clip_box->width, clip_box->height);
    glUniform2f(shader->corners.position, clip_box->x, clip_box->y);
    uniform_corner_radii_set(&shader->corners.radius, &tex_options->corners);

    glUniform2f(shader->corners.clip_size, clipped_region_box.width, clipped_region_box.height);

    glUniform1i(shader->corners.clip_inside, fx_options->clipped_region.inside);
    glUniform2f(shader->corners.clip_position, clipped_region_box.x, clipped_region_box.y);
    uniform_corner_radii_set(&shader->corners.clip_radius, &clipped_region_corners);
    glUniform1i(shader->corners.corner_shape, renderer->corner_shape);
  }

  set_proj_matrix(blur->proj, pass->projection_matrix, &dst_box);
  set_tex_matrix(
      blur->tex_proj, WL_OUTPUT_TRANSFORM_NORMAL,
      &(struct wlr_fbox){
          .x = (double)offset_x / level_width,
          .y = (double)offset_y / level_height,
          .width = (double)width / level_width,
          .height = (double)height / level_height,
      }
  );

  if (fx_options->shell != NULL) {
    render_shell(pass, fx_options, &renderer->shaders.shell_blur, &dst_box, &clip_region);
  } else {
    render(&dst_box, &clip_region, blur->pos_attrib);
  }
  unbind_region_mask(tex_options);
  pixman_region32_fini(&clip_region);

  glBindTexture(texture->target, 0);

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

bool fx_render_pass_live_blur_level_ready(
    const struct fx_gles_render_pass* pass, const struct fx_offscreen_buffers* fbos, uint64_t generation
) {
  if (fbos == NULL || fbos->live_blur_level == NULL || fbos->live_blur_generation != generation) {
    return false;
  }
  const struct fx_framebuffer* level = fbos->live_blur_level;
  return level->buffer->width == blur_level_dim(pass->buffer->buffer->width, 2)
      && level->buffer->height == blur_level_dim(pass->buffer->buffer->height, 2)
      && level->drm_format == offscreen_buffer_format(pass, true);
}

// Keeps `texels` of a freshly blurred half-resolution level for later frames.
// The kept buffer has the level's size and format, so a later composite samples
// it exactly as it would sample the level; a new allocation starts a new
// generation, which makes every texel kept before stale.
static bool
store_live_blur_level(struct fx_gles_render_pass* pass, struct fx_framebuffer* level, const pixman_region32_t* texels) {
  struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  if (fbos == NULL || texels == NULL) {
    return false;
  }
  const struct fx_framebuffer* kept = fbos->live_blur_level;
  if (kept == NULL
      || kept->buffer->width != level->buffer->width
      || kept->buffer->height != level->buffer->height
      || kept->drm_format != level->drm_format) {
    fbos->live_blur_generation++;
    if (ensure_offscreen_buffer_size(pass, &fbos->live_blur_level, true, level->buffer->width, level->buffer->height)
        == NULL) {
      return false;
    }
    if (fbos->live_blur_level->drm_format != level->drm_format) {
      return false;
    }
  }
  fx_offscreen_buffers_use_live_blur(fbos);
  pixman_region32_t region;
  pixman_region32_init(&region);
  pixman_region32_copy(&region, texels);
  const bool copied = fx_render_pass_read_to_buffer(pass, &region, fbos->live_blur_level, level);
  pixman_region32_fini(&region);
  return copied;
}

void fx_render_pass_add_blur(struct fx_gles_render_pass* pass, struct fx_render_blur_pass_options* fx_options) {
  if (fx_options->shell != NULL && fx_options->blur_strength <= 0.0f) {
    render_shell_fill(pass, fx_options);
    return;
  }
  const bool backdrop = fx_options->backdrop != NULL;
  if (!backdrop && (fx_options->blur_data == NULL || fx_options->blur_strength <= 0.0F)) {
    return;
  }
  const bool has_strength = !backdrop && fx_options->blur_strength < 1.0F;
  struct blur_data effective_blur = {0};
  if (has_strength) {
    effective_blur = blur_data_apply_strength(fx_options->blur_data, fx_options->blur_strength);
  } else if (fx_options->blur_data != NULL) {
    effective_blur = *fx_options->blur_data;
  }
  if (!backdrop && !is_scene_blur_enabled(&effective_blur)) {
    return;
  }
  if (pass->fx_offscreen_buffers == NULL) {
    wlr_log(WLR_ERROR, "FX Pass offscreen buffers not initialized. Skipping blur...");
    return;
  }

  struct fx_renderer* renderer = pass->buffer->renderer;
  struct fx_render_texture_options* tex_options = &fx_options->tex_options;

  TRACY_BOTH_ZONES_START(renderer);
  push_fx_debug(renderer);

  struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  int out_w, out_h;
  output_target_size(pass, &out_w, &out_h);
  int opt_x = 0;
  int opt_y = 0;
  const bool can_sample_optimized =
      has_strength ? optimized_blur_target_aligned(pass) : optimized_blur_target_offset(pass, &opt_x, &opt_y);
  // The optimized buffers only hold content once an optimized blur node has
  // rendered on this output at the current size. Without that, blur the live
  // pass target rather than an empty buffer.
  const bool use_optimized = !backdrop
      && fx_options->use_optimized_blur
      && can_sample_optimized
      && fbos->optimized_blur_valid
      && fbos->optimized_blur_sdr_tf == linear_sdr_tf(pass)
      && optimized_buffers_fit(pass, fbos)
      && (!has_strength || offscreen_buffer_matches(pass, fbos->optimized_no_blur_buffer, out_w, out_h));
  struct fx_framebuffer* buffer = NULL;
  bool buffer_leased = false;
  // A backdrop program replaces the blur, so the composite always draws its buffer.
  const bool fuse =
      fx_options->shell != NULL || (fx_options->backdrop == NULL && blur_composite_is_copy(pass, tex_options));
  struct blur_data final_upsample = {0};
  TRACY_ZONE_TEXT_f("Use Optimized Blur: %d", fx_options->use_optimized_blur);
  TRACY_ZONE_TEXT_f("Fused Composite: %d", fuse);
  if (backdrop) {
    struct fx_effect_composite glass = *fx_options->backdrop;
    const struct fx_effect_shader* shader = glass.shader;
    const float scale = animation_box_scale(&glass.box, &glass.logical_box);
    struct blur_data input_blur = fx_effect_shader_backdrop_blur(shader, scale);
    const int support = fx_effect_shader_backdrop_support(shader, scale);
    bool source_leased = false;
    struct fx_render_blur_pass_options source_options = *fx_options;
    // Sampling covers the full material rectangle, not just its visible clip.
    source_options.tex_options.base.clip = NULL;
    struct fx_framebuffer* source = animation_backdrop(
        pass, &source_options, support > 0 ? support : blur_data_calc_size(&effective_blur), &source_leased
    );
    struct fx_framebuffer* blurred = NULL;
    struct wlr_texture* texture = fx_texture_from_buffer(&renderer->wlr_renderer, source->buffer);
    if (shader->backdrop_radius > 0 && shader->uses_blur) {
      struct fx_render_blur_pass_options input = *fx_options;
      input.current_buffer = source;
      input.blur_data = &input_blur;
      input.blur_strength = 1.0F;
      pixman_region32_t sample_region;
      pixman_region32_init_rect(&sample_region, glass.box.x, glass.box.y, glass.box.width, glass.box.height);
      wlr_region_expand(&sample_region, &sample_region, (int)ceilf(shader->backdrop_padding * scale));
      input.tex_options.base.clip = &sample_region;
      blurred = get_main_buffer_blur(pass, &input, true, NULL, NULL);
      pixman_region32_fini(&sample_region);
      if (blurred != NULL) {
        glass.blurred_texture = fx_texture_from_buffer(&renderer->wlr_renderer, blurred->buffer);
      }
      if (glass.blurred_texture == NULL) {
        pass->animation_failed = true;
        if (texture != NULL) {
          wlr_texture_destroy(texture);
        }
        fx_scratch_release(fbos, blurred);
        if (source_leased) {
          fx_scratch_release(fbos, source);
        }
        goto finish;
      }
    }
    buffer = acquire_scratch_buffer(pass, true, pass->buffer->buffer->width, pass->buffer->buffer->height);
    buffer_leased = buffer != NULL;
    const bool material_ok = texture != NULL && buffer != NULL && material_composite(pass, &glass, texture, buffer);
    if (texture != NULL) {
      wlr_texture_destroy(texture);
    }
    if (glass.blurred_texture != NULL) {
      wlr_texture_destroy(glass.blurred_texture);
    }
    fx_scratch_release(fbos, blurred);
    if (source_leased) {
      fx_scratch_release(fbos, source);
    }
    if (!material_ok) {
      pass->animation_failed = true;
      goto finish;
    }
  } else if (!use_optimized || has_strength) {
    // Render the blur into its own buffer
    struct fx_render_blur_pass_options blur_options = *fx_options;
    bool backdrop_leased = false;
    struct fx_framebuffer* backdrop = NULL;
    // The scene keeps live blur levels only for blurs of the pass target itself.
    const bool live_cache = !use_optimized
        && fx_options->live_cache != FX_LIVE_BLUR_CACHE_NONE
        && pass->animation_depth == 0
        && pass->group_depth == 0
        && pass->isolation_depth == 0;
    struct fx_framebuffer* cached_level = NULL;
    if (live_cache && fx_options->live_cache == FX_LIVE_BLUR_CACHE_USE) {
      cached_level = fbos->live_blur_level;
      if (!fx_render_pass_live_blur_level_ready(pass, fbos, fbos->live_blur_generation)) {
        wlr_log(WLR_DEBUG, "Kept live blur level does not fit the pass; blurring again");
        cached_level = NULL;
      } else {
        fx_offscreen_buffers_use_live_blur(fbos);
      }
    }
    if (use_optimized) {
      // Re-blur the saved non-blurred version of the optimized blur.
      // Isn't as efficient as just using the optimized blur buffer
      blur_options.current_buffer = fbos->optimized_no_blur_buffer;
    } else if (cached_level != NULL) {
      // Only the bounds are read from the backdrop: the kept level replaces its blur.
      blur_options.current_buffer = pass->buffer;
    } else {
      backdrop = animation_backdrop(pass, fx_options, blur_data_calc_size(&effective_blur), &backdrop_leased);
      blur_options.current_buffer = backdrop;
    }
    buffer = get_main_buffer_blur(pass, &blur_options, fuse, fuse ? &final_upsample : NULL, cached_level);
    buffer_leased = buffer != NULL && buffer != cached_level;
    if (backdrop_leased) {
      fx_scratch_release(fbos, backdrop);
    }
    if (live_cache && fx_options->live_cache == FX_LIVE_BLUR_CACHE_STORE && fuse && buffer != NULL) {
      const bool stored = store_live_blur_level(pass, buffer, fx_options->live_cache_store);
      if (fx_options->live_cache_stored != NULL) {
        *fx_options->live_cache_stored = stored;
      }
    }
  } else {
    final_upsample = effective_blur;
    if (fuse) {
      buffer = fbos->optimized_blur_buffer;
    } else {
      const struct wlr_box full_bounds = {0, 0, out_w, out_h};
      struct fx_framebuffer* full_buffer = acquire_scratch_buffer(pass, true, full_bounds.width, full_bounds.height);
      if (full_buffer != NULL) {
        struct fx_render_blur_pass_options upsample_opts = *fx_options;
        pixman_region32_t shifted_clip;
        pixman_region32_t* clip_for_damage = NULL;
        if (fx_options->tex_options.base.clip != NULL) {
          pixman_region32_init(&shifted_clip);
          pixman_region32_copy(&shifted_clip, fx_options->tex_options.base.clip);
          pixman_region32_translate(&shifted_clip, opt_x, opt_y);
          clip_for_damage = &shifted_clip;
        }
        pixman_region32_t damage;
        init_blur_damage_region(
            &damage, clip_for_damage, NULL, blur_data_calc_size(&final_upsample), full_bounds.width, full_bounds.height
        );
        if (clip_for_damage != NULL) {
          pixman_region32_fini(&shifted_clip);
        }
        upsample_opts.current_buffer = fbos->optimized_blur_buffer;
        upsample_opts.blur_data = &final_upsample;
        upsample_opts.tex_options.base.transform = WL_OUTPUT_TRANSFORM_NORMAL;
        upsample_opts.tex_options.base.filter_mode = WLR_SCALE_FILTER_BILINEAR;
        upsample_opts.tex_options.base.clip = &damage;
        render_blur_segments(
            pass, &upsample_opts, &renderer->shaders.blur2, &renderer->shaders.blur2_with_effects, 2, 1, &full_bounds,
            full_buffer
        );
        pixman_region32_fini(&damage);
        fx_framebuffer_bind(pass->buffer);
        buffer = full_buffer;
        buffer_leased = true;
      }
    }
  }
  TRACY_ZONE_TEXT_f("Optimized Blur Successfully Used: %d", buffer && use_optimized);
  if (!buffer) {
    pass->animation_failed = true;
    goto finish;
  }
  struct wlr_texture* wlr_texture = fx_texture_from_buffer(&renderer->wlr_renderer, buffer->buffer);
  if (wlr_texture == NULL) {
    pass->animation_failed = true;
    goto finish;
  }
  struct fx_texture* blur_texture = fx_get_texture(wlr_texture);

  // Visibility/damage regions can extend beyond the node at fractional
  // output scales. The full-output composite quad must still paint only the
  // original blur box; the expanded blur kernel is sampling support, not ink.
  const pixman_region32_t* original_clip = tex_options->base.clip;
  pixman_region32_t composite_clip;
  pixman_region32_init_rect(
      &composite_clip, tex_options->base.dst_box.x, tex_options->base.dst_box.y, tex_options->base.dst_box.width,
      tex_options->base.dst_box.height
  );
  if (original_clip != NULL) {
    pixman_region32_intersect(&composite_clip, &composite_clip, original_clip);
  }

  // Get a stencil of the window ignoring transparent regions. The composite
  // below draws only inside composite_clip, so only that part is cleared.
  // Pixels the mask is known to pass are composited without the stencil, so
  // the stencil is cleared and the mask drawn only over the rest.
  bool masked = false;
  const bool has_mask = fx_options->mask_texture_count > 0 || fx_options->tex_options.base.texture != NULL;
  pixman_region32_t mask_draw;
  pixman_region32_t plain_draw;
  pixman_region32_init(&mask_draw);
  pixman_region32_init(&plain_draw);
  struct wlr_texture* region_mask = tex_options->region_mask;
  const struct wlr_box* title = &fx_options->unmasked_box;
  const bool shared_title = region_mask != NULL && !wlr_box_empty(title);
  if (shared_title) {
    // The title shares the same backdrop and UVs, but the client's mask only applies below it.
    pixman_region32_intersect_rect(&plain_draw, &composite_clip, title->x, title->y, title->width, title->height);
    pixman_region32_subtract(&mask_draw, &composite_clip, &plain_draw);
  } else if (fx_options->ignore_alpha > 0.0F && has_mask) {
    pixman_region32_t clear;
    if (fx_options->mask_pass_region != NULL) {
      pixman_region32_subtract(&mask_draw, &composite_clip, fx_options->mask_pass_region);
      pixman_region32_intersect(&plain_draw, &composite_clip, fx_options->mask_pass_region);
      pixman_region32_init(&clear);
      pixman_region32_copy(&clear, &mask_draw);
    } else {
      // One clear over the bounding box is cheaper than one per damage rectangle.
      pixman_region32_copy(&mask_draw, &composite_clip);
      const pixman_box32_t* bounds = pixman_region32_extents(&composite_clip);
      pixman_region32_init_rect(&clear, bounds->x1, bounds->y1, bounds->x2 - bounds->x1, bounds->y2 - bounds->y1);
    }
    // A mask that passes every pixel the composite draws changes nothing.
    if (pixman_region32_not_empty(&mask_draw)) {
      masked = stencil_mask_init(pass, &clear);
    }
    pixman_region32_fini(&clear);
  }
  if (masked) {
    const bool prev_suppress_capture = pass->suppress_capture_draws;
    pass->suppress_capture_draws = true;
    if (fx_options->mask_texture_count > 0) {
      for (size_t i = 0; i < fx_options->mask_texture_count; i++) {
        struct fx_render_texture_options mask_options = fx_options->mask_textures[i];
        mask_options.base.clip = &mask_draw;
        mask_options.discard_transparent = fx_options->ignore_alpha;
        mask_options.clipped_region = fx_options->clipped_region;
        fx_render_pass_add_texture(pass, &mask_options);
      }
    } else {
      struct fx_render_texture_options mask_options = fx_options->tex_options;
      mask_options.base.clip = &mask_draw;
      mask_options.discard_transparent = fx_options->ignore_alpha;
      mask_options.clipped_region = fx_options->clipped_region;
      fx_render_pass_add_texture(pass, &mask_options);
    }
    if (!wlr_box_empty(&fx_options->unmasked_box)) {
      const struct fx_render_rect_options band = {
          .base =
              {
                  .box = fx_options->unmasked_box,
                  .color = {1, 1, 1, 1},
                  .clip = &mask_draw,
              },
          .clipped_region = fx_options->clipped_region,
      };
      fx_render_pass_add_rect(pass, &band);
    }
    pass->suppress_capture_draws = prev_suppress_capture;

    stencil_mask_close(true);
  }

  const bool sampled_optimized = use_optimized && !has_strength;
  const bool split = masked || shared_title;
  // Draw masked pixels first, then pixels that bypass the stencil or the client region.
  for (int part = 0; part < 2; part++) {
    if (part == 1) {
      if (!split || pixman_region32_empty(&plain_draw)) {
        break;
      }
      if (masked) {
        glDisable(GL_STENCIL_TEST);
      }
      tex_options->region_mask = NULL;
    }
    tex_options->base.clip = !split ? &composite_clip : part == 0 ? &mask_draw : &plain_draw;
    if (pixman_region32_empty(tex_options->base.clip)) {
      continue;
    }
    if (fuse) {
      render_blur_composite(
          pass, fx_options, buffer, blur_texture, &final_upsample,
          sampled_optimized ? out_w : pass->buffer->buffer->width,
          sampled_optimized ? out_h : pass->buffer->buffer->height, sampled_optimized ? opt_x : 0,
          sampled_optimized ? opt_y : 0
      );
    } else {
      const int src_x = sampled_optimized ? opt_x : 0;
      const int src_y = sampled_optimized ? opt_y : 0;
      const int draw_w =
          pass->buffer->buffer->width < buffer->buffer->width ? pass->buffer->buffer->width : buffer->buffer->width;
      const int draw_h =
          pass->buffer->buffer->height < buffer->buffer->height ? pass->buffer->buffer->height : buffer->buffer->height;
      // Draw the blurred texture
      tex_options->base.dst_box = (struct wlr_box){
          .x = 0,
          .y = 0,
          .width = draw_w,
          .height = draw_h,
      };
      tex_options->base.src_box = (struct wlr_fbox){
          .x = src_x,
          .y = src_y,
          .width = draw_w,
          .height = draw_h,
      };
      tex_options->base.texture = &blur_texture->wlr_texture;
      if (pass->has_color_transform) {
        tex_options->base.transfer_function = WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR;
      }
      // since we're capturing from the fbo, transform will always be normal
      tex_options->base.transform = WL_OUTPUT_TRANSFORM_NORMAL;
      tex_options->clipped_region = fx_options->clipped_region;
      fx_render_pass_add_texture(pass, tex_options);
    }
  }

  tex_options->region_mask = region_mask;
  tex_options->base.clip = original_clip;
  pixman_region32_fini(&mask_draw);
  pixman_region32_fini(&plain_draw);
  pixman_region32_fini(&composite_clip);

  wlr_texture_destroy(&blur_texture->wlr_texture);

  // Finish stenciling
  if (masked) {
    stencil_mask_fini();
  }

finish:
  if (buffer_leased) {
    fx_scratch_release(fbos, buffer);
  }
  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
}

static bool optimized_blur_usable(const struct fx_gles_render_pass* pass, const struct fx_offscreen_buffers* fbos) {
  return optimized_blur_target_aligned(pass)
      && fbos != NULL
      && fbos->optimized_blur_buffer != NULL
      && fbos->optimized_blur_valid
      && fbos->optimized_blur_sdr_tf == linear_sdr_tf(pass)
      && optimized_buffers_fit(pass, fbos);
}

bool fx_render_pass_has_usable_optimized_blur(
    const struct fx_gles_render_pass* pass, const struct fx_offscreen_buffers* fbos
) {
  return optimized_blur_usable(pass, fbos);
}

bool fx_render_pass_add_optimized_blur(
    struct fx_gles_render_pass* pass, struct fx_render_blur_pass_options* fx_options
) {
  if (!optimized_blur_target_aligned(pass)) {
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
  const int half_w = blur_level_dim(pass->buffer->buffer->width, 2);
  const int half_h = blur_level_dim(pass->buffer->buffer->height, 2);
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
      animation_backdrop(pass, &blur_options, blur_data_calc_size(fx_options->blur_data), &backdrop_leased);
  if (blur_buffer != NULL && (pass->skip_optimized_no_blur || no_blur_buffer != NULL)) {
    blur_options.current_buffer = backdrop;
    fx_buffer = get_main_buffer_blur(pass, &blur_options, true, NULL, NULL);
  }
  bool rendered = false;
  if (fx_buffer != NULL) {
    // Include the Down/Up-sample kernel halo around dst_box so fused/split
    // consumers and partial-strength re-blurs near dst_box edges have valid neighbors.
    struct blur_data effective_blur = blur_data_apply_strength(fx_options->blur_data, fx_options->blur_strength);
    pixman_region32_t expanded_clip;
    init_blur_damage_region(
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
    fbos->optimized_blur_sdr_tf = linear_sdr_tf(pass);
  }
  if (backdrop_leased) {
    fx_scratch_release(fbos, backdrop);
  }

  pixman_region32_fini(&clip);

  pop_fx_debug(renderer);
  TRACY_BOTH_ZONES_END;
  return rendered;
}

bool fx_render_pass_read_to_buffer(
    struct fx_gles_render_pass* pass, pixman_region32_t* _region, struct fx_framebuffer* dst_buffer,
    struct fx_framebuffer* src_buffer
) {
  if (!_region || !pixman_region32_not_empty(_region)) {
    return true;
  }
  bool copied = false;
  TRACY_BOTH_ZONES_START(pass->buffer->renderer);

  pixman_region32_t region;
  pixman_region32_init(&region);
  pixman_region32_copy(&region, _region);

  struct fx_renderer* renderer = pass->buffer->renderer;
  struct wlr_texture* src_tex = renderer->fail_target_copies_for_test
      ? NULL
      : fx_texture_from_buffer(&renderer->wlr_renderer, src_buffer->buffer);
  if (src_tex == NULL) {
    goto done;
  }

  const int dst_w = dst_buffer->buffer->width;
  const int dst_h = dst_buffer->buffer->height;
  const int src_w = src_buffer->buffer->width;
  const int src_h = src_buffer->buffer->height;
  const int copy_w = dst_w < src_w ? dst_w : src_w;
  const int copy_h = dst_h < src_h ? dst_h : src_h;

  // These buffers hold whatever the pass target holds, so the copy must not
  // convert anything. In two-pass mode that is linear light: leaving the
  // transfer function unset would make the texture path treat the source as
  // sRGB-encoded and decode it, darkening the copied region on every hop.
  // EXT_LINEAR selects the identity conversion.
  struct wlr_render_texture_options options = {
      .texture = src_tex,
      .clip = &region,
      .transform = WL_OUTPUT_TRANSFORM_NORMAL,
      .blend_mode = WLR_RENDER_BLEND_MODE_NONE,
      // A 1:1 copy: bilinear taps blend in the empty texels next to a partial
      // region at large coordinates, and on 10-bit and FP16 targets that error
      // compounds across frames into a stripe along the region's edge.
      .filter_mode = WLR_SCALE_FILTER_NEAREST,
      .dst_box =
          (struct wlr_box){
              .x = 0,
              .y = 0,
              .width = copy_w,
              .height = copy_h,
          },
      .src_box = (struct wlr_fbox){
          .x = 0,
          .y = 0,
          .width = copy_w,
          .height = copy_h,
      },
  };
  if (pass->has_color_transform) {
    options.transfer_function = WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR;
  }

  // Draw onto the dst_buffer. Only the pass target feeds the output
  // transform, so a copy into an offscreen buffer must not extend the
  // region that gets copied out at submit time.
  const bool suppress_updated = pass->suppress_updated;
  const bool suppress_capture = pass->suppress_capture_draws;
  const struct temp_viewport vp = temp_viewport_begin(pass, copy_w, copy_h);
  pass->suppress_updated = suppress_updated || dst_buffer != pass->buffer;
  pass->suppress_capture_draws = suppress_capture || dst_buffer != pass->buffer;
  if (dst_buffer != pass->buffer) {
  }
  fx_framebuffer_bind(dst_buffer);
  wlr_render_pass_add_texture(&pass->base, &options);
  pass->suppress_updated = suppress_updated;
  pass->suppress_capture_draws = suppress_capture;
  wlr_texture_destroy(src_tex);

  // Bind back to the main WLR buffer
  fx_framebuffer_bind(pass->buffer);
  temp_viewport_end(pass, &vp);
  copied = true;

done:
  pass->animation_failed |= !copied;
  TRACY_BOTH_ZONES_END;

  pixman_region32_fini(&region);
  return copied;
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
      ok = pixman_region32_not_empty(&pass->updated_region) && render_pass_apply_output_transform(pass);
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

void fx_renderer_fail_target_copies_for_test(struct wlr_renderer* renderer, bool fail) {
  fx_get_renderer(renderer)->fail_target_copies_for_test = fail;
}

void fx_renderer_fail_animation_capture_for_test(struct wlr_renderer* renderer, bool fail) {
  fx_get_renderer(renderer)->fail_animation_capture_for_test = fail;
}

void fx_render_pass_release_shadow_caster(struct fx_gles_render_pass* pass, struct wlr_texture* caster) {
  if (caster != NULL) {
    wlr_texture_destroy(caster);
  }
  if (pass != NULL && pass->shadow_caster_fb != NULL) {
    fx_scratch_release(pass->fx_offscreen_buffers, pass->shadow_caster_fb);
    pass->shadow_caster_fb = NULL;
  }
}

void fx_renderer_fail_effect_capture_for_test(struct wlr_renderer* renderer, bool fail) {
  fx_get_renderer(renderer)->fail_effect_capture_for_test = fail;
}

void fx_renderer_split_blur_composite_for_test(struct wlr_renderer* renderer, bool split) {
  fx_get_renderer(renderer)->split_blur_composite_for_test = split;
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

struct fx_gles_render_pass* fx_begin_buffer_pass(
    struct fx_framebuffer* buffer, struct wlr_egl_context* prev_ctx, struct fx_render_timer* timer,
    struct wlr_drm_syncobj_timeline* signal_timeline, uint64_t signal_point,
    struct wlr_color_transform* color_transform, struct fx_offscreen_buffers* output_buffers,
    enum wlr_color_transfer_function pq_sdr_transfer, bool offscreen_composition
) {
  struct fx_renderer* renderer = buffer->renderer;
  struct wlr_buffer* wlr_buffer = buffer->buffer;
  const bool has_color_transform = color_transform != NULL;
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

  struct fx_framebuffer* target = buffer;
  enum wlr_color_transfer_function sdr_tf = WLR_COLOR_TRANSFER_FUNCTION_SRGB;
  if (has_color_transform) {
    struct output_transform_state state = {
        .tf = WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR,
    };
    wlr_matrix_identity(state.matrix);
    if (!output_transform_collect(&state, color_transform)) {
      log_unsupported_output_transform();
      free(pass);
      return NULL;
    }
    // The supplied transform's EOTF stage says how the frame is written, not
    // how its content is decoded: untagged SDR is sRGB, so only a PQ
    // destination reselects the SDR decode curve (the sdr_transfer setting).
    if (state.tf == WLR_COLOR_TRANSFER_FUNCTION_ST2084_PQ) {
      sdr_tf = pq_sdr_transfer;
    }
    struct wlr_allocator* allocator = output_buffers != NULL ? output_buffers->allocator : renderer->allocator;
    if (allocator == NULL) {
      wlr_log(WLR_ERROR, "No allocator available for FP16 blend buffer");
      free(pass);
      return NULL;
    }

    struct fx_framebuffer** blend_buffer =
        output_buffers != NULL ? &output_buffers->blend_buffer : &buffer->blend_buffer;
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
            || output_buffers->blend_sdr_tf != sdr_tf);
    bool failed = false;
    fx_framebuffer_get_or_create_custom(
        renderer, allocator, wlr_buffer->width, wlr_buffer->height, DRM_FORMAT_ABGR16161616F, blend_buffer, &failed
    );
    if (failed || *blend_buffer == NULL) {
      if (output_buffers != NULL) {
        output_buffers->blend_valid = false;
      }
      free(pass);
      return NULL;
    }
    if (output_buffers != NULL) {
      if (needs_full_damage) {
        output_buffers->blend_valid = false;
        output_buffers->sdr_capture_generation = 0;
      }
      output_buffers->blend_sdr_tf = sdr_tf;
      pass->needs_full_damage = needs_full_damage;
    } else {
      (*blend_buffer)->blend_parent = buffer;
    }
    target = *blend_buffer;
    memcpy(pass->output_matrix, state.matrix, sizeof(pass->output_matrix));
    pass->output_tf = state.tf;
    if (state.icc != NULL) {
      struct fx_lut_texture* lut = get_or_create_lut_texture(renderer, state.icc, false);
      if (lut == NULL) {
        free(pass);
        return NULL;
      }
      pass->output_icc_lut = lut->texture;
      pass->output_icc_lut_dim = lut->dim;
    }
    if (state.lut != NULL) {
      struct fx_lut_texture* lut = get_or_create_lut_texture(renderer, &state.lut->base, false);
      if (lut == NULL) {
        free(pass);
        return NULL;
      }
      pass->output_lut = lut->texture;
      pass->output_lut_dim = lut->dim;
    }
  } else if (offscreen_composition) {
    if (output_buffers == NULL || output_buffers->allocator == NULL) {
      free(pass);
      return NULL;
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
      free(pass);
      return NULL;
    }

    target = *composition;
    pass->offscreen_composition = true;
    wlr_matrix_identity(pass->output_matrix);
    pass->output_tf = WLR_COLOR_TRANSFER_FUNCTION_EXT_LINEAR;
  }

  GLint fbo = fx_framebuffer_get_fbo(target);
  if (!fbo) {
    if (pass->offscreen_composition) {
      output_buffers->sdr_composition_valid = false;
    }
    free(pass);
    return NULL;
  }

  wlr_render_pass_init(&pass->base, &render_pass_impl);
  wlr_buffer_lock(wlr_buffer);
  pass->buffer = target;
  pass->output_buffer = buffer;
  pass->timer = timer;
  pass->prev_ctx = *prev_ctx;
  pass->has_color_transform = has_color_transform;
  pass->sdr_tf = sdr_tf;
  buffer->sdr_capture_tf = sdr_tf;
  pass->color_transform = has_color_transform ? wlr_color_transform_ref(color_transform) : NULL;
  pass->output_buffers = output_buffers;
  if (signal_timeline != NULL) {
    pass->signal_timeline = wlr_drm_syncobj_timeline_ref(signal_timeline);
    pass->signal_point = signal_point;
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
