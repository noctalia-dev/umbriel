#include "render/fx_renderer/pass/capture.h"

#include "render/fx_renderer/fx_renderer.h"
#include "render/fx_renderer/pass/blur.h"
#include "render/fx_renderer/pass/targets.h"
#include "render/pass.h"
#include "umbrielfx/render/fx_renderer/fx_offscreen_buffers.h"
#include "util/matrix.h"

#include <assert.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/util/log.h>

bool fx_pass_push_capture(struct fx_gles_render_pass* pass, const struct wlr_box* box, bool group) {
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
  struct fx_framebuffer* target = fx_pass_acquire_scratch(pass, true, width, height);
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
  return fx_pass_push_capture(pass, box, true);
}

bool fx_render_pass_begin_animation(struct fx_gles_render_pass* pass) {
  const struct wlr_box box = {.width = pass->buffer->buffer->width, .height = pass->buffer->buffer->height};
  return fx_pass_push_capture(pass, &box, false);
}

bool fx_render_pass_begin_animation_box(struct fx_gles_render_pass* pass, const struct wlr_box* box) {
  return fx_pass_push_capture(pass, box, false);
}

bool fx_render_pass_begin_isolation(struct fx_gles_render_pass* pass) {
  if (pass->isolation_depth != 0 || !fx_render_pass_begin_animation(pass)) {
    pass->animation_failed = true;
    return false;
  }
  pass->isolation_depth = pass->animation_depth;
  return true;
}

struct wlr_texture* fx_pass_pop_capture_buffer(struct fx_gles_render_pass* pass, struct fx_framebuffer** out_fb) {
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

struct wlr_texture* fx_pass_pop_capture(struct fx_gles_render_pass* pass) {
  return fx_pass_pop_capture_buffer(pass, NULL);
}

void fx_render_pass_cancel_isolation(struct fx_gles_render_pass* pass) {
  assert(pass->isolation_depth == pass->animation_depth);
  wlr_texture_destroy(fx_pass_pop_capture(pass));
  pass->isolation_depth = 0;
  pass->isolation_content = false;
}

void fx_render_pass_end_capture(
    struct fx_gles_render_pass* pass, const struct wlr_box* box, const pixman_region32_t* clip
) {
  struct wlr_texture* texture = fx_pass_pop_capture(pass);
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

// Backdrop blur inside a captured group must see the scene beneath the group,
// plus already rendered siblings in every enclosing capture, not transparent
// scratch storage. Build that view without applying the pending parent effects.
struct fx_framebuffer* fx_pass_compose_backdrop(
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
      fx_pass_acquire_scratch(pass, true, pass->buffer->buffer->width, pass->buffer->buffer->height);
  if (target == NULL) {
    return saved;
  }
  *out_leased = true;
  pixman_region32_t backdrop_clip;
  fx_blur_damage_region(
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

void fx_renderer_fail_animation_capture_for_test(struct wlr_renderer* renderer, bool fail) {
  fx_get_renderer(renderer)->fail_animation_capture_for_test = fail;
}
