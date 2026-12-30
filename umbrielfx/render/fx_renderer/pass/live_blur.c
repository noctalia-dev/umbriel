#include "render/fx_renderer/pass/live_blur.h"

#include "render/fx_renderer/fx_renderer.h"
#include "render/fx_renderer/pass/blur.h"
#include "render/fx_renderer/pass/targets.h"
#include "umbrielfx/render/fx_renderer/fx_offscreen_buffers.h"
#include "umbrielfx/render/pass.h"

#include <wlr/types/wlr_buffer.h>

bool fx_render_pass_live_blur_level_ready(
    const struct fx_gles_render_pass* pass, const struct fx_offscreen_buffers* fbos, uint64_t generation
) {
  if (fbos == NULL || fbos->live_blur_level == NULL || fbos->live_blur_generation != generation) {
    return false;
  }
  const struct fx_framebuffer* level = fbos->live_blur_level;
  return level->buffer->width == fx_blur_level_dim(pass->buffer->buffer->width, 2)
      && level->buffer->height == fx_blur_level_dim(pass->buffer->buffer->height, 2)
      && level->drm_format == fx_pass_offscreen_format(pass, true);
}

// The kept buffer has the level's size and format, so a later composite samples it exactly as it would sample the
// level; a new allocation starts a new generation, which makes every texel kept before stale.
bool fx_live_blur_store_level(
    struct fx_gles_render_pass* pass, struct fx_framebuffer* level, pixman_region32_t* texels
) {
  struct fx_offscreen_buffers* fbos = pass->fx_offscreen_buffers;
  const struct fx_framebuffer* kept = fbos->live_blur_level;
  if (kept == NULL
      || kept->buffer->width != level->buffer->width
      || kept->buffer->height != level->buffer->height
      || kept->drm_format != level->drm_format) {
    fbos->live_blur_generation++;
    if (fx_pass_ensure_buffer(pass, &fbos->live_blur_level, true, level->buffer->width, level->buffer->height) == NULL
        || fbos->live_blur_level->drm_format != level->drm_format) {
      return false;
    }
  }
  fx_offscreen_buffers_use_live_blur(fbos);
  return fx_render_pass_read_to_buffer(pass, texels, fbos->live_blur_level, level);
}
