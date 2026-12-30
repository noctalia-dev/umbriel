#include "render/color.h"
#include "render/egl.h"
#include "render/fx_renderer/fx_renderer.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <wlr/util/log.h>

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

struct fx_lut_texture*
fx_lut_texture_get(struct fx_renderer* renderer, struct wlr_color_transform* transform, bool decode) {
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
