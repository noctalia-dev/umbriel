#include "render/fx_renderer/pass/shell.h"

#include "render/fx_renderer/fx_renderer.h"
#include "render/fx_renderer/pass/color.h"
#include "render/fx_renderer/pass/draw.h"
#include "render/pass.h"
#include "umbrielfx/types/scene/blur.h"
#include "umbrielfx/types/wlr_scene.h"

#include <math.h>
#include <wlr/util/transform.h>

static void shell_color(const struct fx_gles_render_pass* pass, GLint uniform, const float color[4]) {
  float rgba[4] = {0, 0, 0, color[3]};
  for (int i = 0; i < 3; ++i) {
    rgba[i] = (pass->has_color_transform ? fx_pass_sdr_to_linear(pass, color[i]) : color[i]) * color[3];
  }
  glUniform4fv(uniform, 1, rgba);
}

void fx_shell_draw(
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
        fx_draw_quads(dst, &region, attrib);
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
  fx_draw_quads(dst, clip, attrib);
}

void fx_shell_fill(struct fx_gles_render_pass* pass, const struct fx_render_blur_pass_options* options) {
  const struct shell_composite_shader* shader = &pass->buffer->renderer->shaders.shell_fill;
  const struct blur_shader* base = &shader->composite.blur.base;
  const struct wlr_render_texture_options* tex = &options->tex_options.base;
  fx_draw_set_blending(tex->blend_mode);
  glUseProgram(base->program);
  glUniform1f(shader->composite.alpha, wlr_render_texture_options_get_alpha(tex));
  fx_draw_set_projection(base->proj, pass->projection_matrix, &tex->dst_box);
  fx_pass_mark_updated(pass, &tex->dst_box, tex->clip);
  fx_shell_draw(pass, options, shader, &tex->dst_box, tex->clip);
}
