#include "render/fx_renderer/pass/draw.h"

#include "render/fx_renderer/corner_shape.h"
#include "render/fx_renderer/fx_renderer.h"
#include "umbrielfx/render/pass.h"
#include "util/matrix.h"

#include <math.h>
#include <string.h>
#include <wlr/util/region.h>
#include <wlr/util/transform.h>

#define MAX_QUADS 86 // 4kb

uint64_t fx_draw_quads(const struct wlr_box* box, const pixman_region32_t* clip, GLint attrib) {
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

void fx_draw_set_projection(GLint loc, const float proj[9], const struct wlr_box* box) {
  float gl_matrix[9];
  wlr_matrix_identity(gl_matrix);
  wlr_matrix_translate(gl_matrix, box->x, box->y);
  wlr_matrix_scale(gl_matrix, box->width, box->height);
  wlr_matrix_multiply(gl_matrix, proj, gl_matrix);
  glUniformMatrix3fv(loc, 1, GL_FALSE, gl_matrix);
}

void fx_draw_make_tex_matrix(float tex_matrix[9], enum wl_output_transform trans, const struct wlr_fbox* box) {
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

void fx_draw_set_tex_matrix(GLint loc, enum wl_output_transform trans, const struct wlr_fbox* box) {
  float tex_matrix[9];
  fx_draw_make_tex_matrix(tex_matrix, trans, box);
  glUniformMatrix3fv(loc, 1, GL_FALSE, tex_matrix);
}

void fx_draw_bind_region_mask(
    const struct fx_render_texture_options* options, GLint enabled, GLint sampler, GLint matrix
) {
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
  fx_draw_make_tex_matrix(transform, options->region_mask_transform, &(struct wlr_fbox){.width = 1, .height = 1});
  wlr_matrix_scale(transform, 1.0 / box->width, 1.0 / box->height);
  wlr_matrix_translate(transform, -box->x, -box->y);
  glUniformMatrix3fv(matrix, 1, GL_FALSE, transform);
  glActiveTexture(GL_TEXTURE0);
}

void fx_draw_unbind_region_mask(const struct fx_render_texture_options* options) {
  if (options->region_mask == NULL) {
    return;
  }
  glActiveTexture(GL_TEXTURE3);
  glBindTexture(GL_TEXTURE_2D, 0);
  glActiveTexture(GL_TEXTURE0);
}

void fx_draw_set_blending(enum wlr_render_blend_mode mode) {
  switch (mode) {
  case WLR_RENDER_BLEND_MODE_PREMULTIPLIED:
    glEnable(GL_BLEND);
    break;
  case WLR_RENDER_BLEND_MODE_NONE:
    glDisable(GL_BLEND);
    break;
  }
}

bool fx_draw_clip_region(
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

struct fx_draw_viewport fx_draw_viewport_begin(struct fx_gles_render_pass* pass, int width, int height) {
  struct fx_draw_viewport vp = {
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

void fx_draw_viewport_end(struct fx_gles_render_pass* pass, const struct fx_draw_viewport* vp) {
  if (!vp->active) {
    return;
  }
  memcpy(pass->projection_matrix, vp->saved_projection, sizeof(vp->saved_projection));
  glViewport(0, 0, vp->saved_w, vp->saved_h);
}
