#include "render/fx_renderer/pass/effect_composite.h"

#include "render/fx_renderer/animation_history.h"
#include "render/fx_renderer/effect.h"
#include "render/fx_renderer/fx_renderer.h"
#include "render/fx_renderer/pass/capture.h"
#include "render/fx_renderer/pass/color.h"
#include "render/fx_renderer/pass/effect_draw.h"
#include "render/fx_renderer/pass/effect_light.h"
#include "render/fx_renderer/pass/targets.h"
#include "umbrielfx/render/fx_renderer/fx_offscreen_buffers.h"
#include "umbrielfx/render/pass.h"
#include "util/matrix.h"

#include <stdlib.h>
#include <string.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/util/log.h>
#include <wlr/util/transform.h>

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

// Draws `texture` through the composite's program over `composite->box`, the
// drawn box. `source_box` is the region of `texture` that maps onto it.
static void effect_composite(
    struct fx_gles_render_pass* pass, const struct fx_effect_composite* composite, struct wlr_texture* texture,
    const struct wlr_box* source_box
) {
  struct fx_effect_shader* shader = composite->shader;
  const struct fx_animation_parameters* parameters = composite->parameters;
  const enum wl_output_transform transform = composite->transform;
  const pixman_region32_t* capture_clip = composite->capture_clip;
  const pixman_region32_t* output_clip = composite->output_clip;
  const bool update_history = composite->update_history;
  const struct wlr_box* box = &composite->box;
  struct fx_renderer* renderer = pass->buffer->renderer;
  struct fx_animation_output_history* output_history = NULL;
  struct fx_effect_draw draw = {.texture = texture, .source_box = *source_box, .box = *box};
  const uint32_t format = fx_pass_offscreen_format(pass, true);
  // A kept result goes through the history entry's result buffer, as a
  // history program's result goes through its own buffers.
  const bool cacheable = composite->cache != NULL && update_history && !fx_effect_shader_uses_history(shader);
  bool cache_result = false;
  if ((shader->previous_tex >= 0 || cacheable) && composite->history != NULL && composite->output != NULL) {
    output_history = fx_animation_history_get_output(
        composite->history, composite->output, renderer, composite->role, update_history
    );
    if (output_history != NULL && update_history && !fx_animation_history_matches(output_history, format, transform)) {
      fx_animation_history_set_format(output_history, format, transform);
    }
    if (output_history != NULL && cacheable) {
      const bool repeated =
          output_history->has_last_key && effect_cache_key_equal(&output_history->last_key, composite->cache);
      if (!repeated) {
        // The kept result belongs to inputs that are gone.
        fx_animation_output_history_drop_result(output_history);
        output_history->last_key = *composite->cache;
        output_history->has_last_key = true;
      }
      cache_result = repeated && composite->cache_complete;
    }
    if (shader->previous_tex >= 0
        && output_history != NULL
        && output_history->valid
        && fx_animation_history_matches(output_history, format, transform)) {
      struct fx_framebuffer* previous = output_history->buffers[output_history->previous];
      struct wlr_texture* previous_texture = fx_texture_from_buffer(&renderer->wlr_renderer, previous->buffer);
      if (previous_texture != NULL && fx_get_texture(previous_texture)->target == GL_TEXTURE_2D) {
        draw.previous_texture = previous_texture;
      } else if (previous_texture != NULL) {
        wlr_texture_destroy(previous_texture);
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
          ? fx_animation_history_queue_result(
                pass, output_history, composite->cache, fx_pass_linear_sdr_tf(pass), pass->has_color_transform
            )
          : fx_animation_history_queue_update(pass, output_history, write);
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
      struct fx_effect_draw history_draw = draw;
      history_draw.box = (struct wlr_box){.width = box->width, .height = box->height};
      history_draw.projection = history_projection;
      pixman_region32_t history_clip;
      if (capture_clip != NULL) {
        pixman_region32_init(&history_clip);
        pixman_region32_copy(&history_clip, capture_clip);
        pixman_region32_translate(&history_clip, -box->x, -box->y);
        pixman_region32_intersect_rect(&history_clip, &history_clip, 0, 0, box->width, box->height);
        history_draw.clip = &history_clip;
      }
      fx_effect_draw(pass, composite, &history_draw);
      if (capture_clip != NULL) {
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
        fx_effect_light_emit(pass, composite, &draw);
      }
      if (draw.previous_texture != NULL) {
        wlr_texture_destroy(draw.previous_texture);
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
  draw.clip = output_clip;
  draw.projection = pass->projection_matrix;
  draw.blend = !composite->replace;
  draw.mark_updated = true;
  fx_effect_draw(pass, composite, &draw);
  if (composite->light != NULL) {
    fx_effect_light_emit(pass, composite, &draw);
  }
  if (draw.previous_texture != NULL) {
    wlr_texture_destroy(draw.previous_texture);
  }
}

// Looks up the entry holding a result for `composite->cache` without creating it or adopting `renderer`.
static struct fx_animation_output_history* effect_cache_lookup(
    const struct fx_effect_composite* composite, struct fx_renderer* renderer, const struct fx_gles_render_pass* pass
) {
  const struct fx_effect_light_cache* light = composite->light;
  if (composite->history == NULL || composite->output == NULL || composite->cache == NULL) {
    return NULL;
  }
  struct fx_animation_output_history* output_history;
  wl_list_for_each(output_history, &composite->history->outputs, link) {
    if (output_history->output != composite->output || output_history->role != composite->role) {
      continue;
    }
    if (output_history->renderer != renderer
        || !output_history->result_valid
        || output_history->result == NULL
        || !effect_cache_key_equal(&output_history->result_key, composite->cache)) {
      return NULL;
    }
    // The light pyramid holds the emission of the last composite; a new or
    // reset cache has none, and only a composite fills it.
    if (light != NULL && (!light->valid || light->renderer != renderer)) {
      return NULL;
    }
    if (pass != NULL
        && (output_history->format != fx_pass_offscreen_format(pass, true)
            || output_history->result_sdr_tf != fx_pass_linear_sdr_tf(pass)
            || output_history->result_linear != pass->has_color_transform)) {
      return NULL;
    }
    return output_history;
  }
  return NULL;
}

bool fx_effect_cache_matches(
    const struct fx_effect_composite* composite, struct fx_renderer* renderer, const struct fx_gles_render_pass* pass
) {
  return effect_cache_lookup(composite, renderer, pass) != NULL;
}

bool fx_render_pass_draw_effect_cache(struct fx_gles_render_pass* pass, const struct fx_effect_composite* composite) {
  struct fx_renderer* renderer = pass->buffer->renderer;
  struct fx_animation_output_history* output_history = effect_cache_lookup(composite, renderer, pass);
  if (output_history == NULL) {
    return false;
  }
  struct wlr_texture* texture = fx_texture_from_buffer(&renderer->wlr_renderer, output_history->result->buffer);
  if (texture == NULL || fx_get_texture(texture)->target != GL_TEXTURE_2D) {
    if (texture != NULL) {
      wlr_texture_destroy(texture);
    }
    // Recompute on the next frame instead of failing again.
    fx_animation_output_history_drop_result(output_history);
    return false;
  }
  struct wlr_box box = composite->box;
  struct wlr_box logical_box = composite->logical_box;
  fx_effect_expand_boxes(&box, &logical_box, composite->expand);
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
  struct wlr_texture* incoming = fx_pass_pop_capture(pass);
  struct wlr_texture* outgoing = fx_pass_pop_capture(pass);
  pass->workspace_incoming = incoming;
  effect_composite(pass, composite, outgoing, &composite->box);
  pass->workspace_incoming = NULL;
  wlr_texture_destroy(outgoing);
  wlr_texture_destroy(incoming);
}

// One preset per scene slot. Each pass reads the previous result and can
// sample the original input. Only the final pass writes to the destination.
bool fx_material_composite(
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
    buffers[i] = fx_pass_acquire_scratch(pass, true, target->buffer->width, target->buffer->height);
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
  fx_effect_expand_boxes(&drawn.box, &drawn.logical_box, composite->expand);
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
  struct wlr_texture* texture = fx_pass_pop_capture(pass);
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
      fx_pass_acquire_scratch(pass, true, pass->buffer->buffer->width, pass->buffer->buffer->height);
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
  fx_material_composite(pass, &in_place, texture, pass->buffer);
  wlr_texture_destroy(texture);
  fx_scratch_release(pass->fx_offscreen_buffers, source);
}
