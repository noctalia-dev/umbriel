#ifndef UMBRIELFX_RENDER_FX_RENDERER_H
#define UMBRIELFX_RENDER_FX_RENDERER_H

#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <wlr/backend.h>
#include <wlr/render/interface.h>
#include <wlr/render/pass.h>
#include <wlr/types/wlr_buffer.h>

struct fx_renderer;
struct wlr_output;

struct wlr_renderer* fx_renderer_create_with_drm_fd(int drm_fd);
/* Creates through GBM without enumerating EGL devices. */
struct wlr_renderer* fx_renderer_create_with_drm_fd_gbm(int drm_fd);
struct wlr_renderer* fx_renderer_create(struct wlr_backend* backend);

struct fx_renderer* fx_get_renderer(struct wlr_renderer* wlr_renderer);

bool fx_renderer_check_ext(struct wlr_renderer* renderer, const char* ext);

/**
 * DMA-BUF layouts passes can render into, readback layouts included.
 */
const struct wlr_drm_format_set* fx_renderer_get_render_formats(struct wlr_renderer* renderer);

/**
 * Whether passes reach this DMA-BUF layout only by reading pixels back into it.
 */
bool fx_renderer_layout_needs_readback(struct wlr_renderer* renderer, uint32_t format, uint64_t modifier);

/**
 * Call before destroying an output's allocator: if the renderer still uses it
 * for buffers of its own, it switches to `replacement`. Other renderers are ignored.
 */
void fx_renderer_replace_allocator(
    struct wlr_renderer* renderer, struct wlr_allocator* allocator, struct wlr_allocator* replacement
);

bool fx_renderer_ignores_implicit_fences(struct wlr_renderer* renderer);

enum fx_corner_shape {
  FX_CORNER_SHAPE_SMOOTH = 0,
  FX_CORNER_SHAPE_CIRCULAR = 1,
};
/**
 * Enables the NVIDIA GPU completion wait for output passes without an explicit
 * synchronization timeline. Enabled by default; capture synchronization is independent.
 */
void fx_renderer_set_nvidia_sync_workaround(struct wlr_renderer* renderer, bool enabled);
/**
 * Selects the corner curve used for rounded surfaces, borders, shadows, and effects.
 * Defaults to FX_CORNER_SHAPE_SMOOTH.
 */
void fx_renderer_set_corner_shape(struct wlr_renderer* renderer, enum fx_corner_shape shape);
GLuint fx_renderer_get_buffer_fbo(struct wlr_renderer* renderer, struct wlr_buffer* buffer);
void fx_renderer_clear_output_effect_buffers(struct wlr_output* output);
// Drop expired scratch buffers between frames without advancing their idle counters.
void fx_renderer_retire_output_scratch(struct wlr_output* output);

/**
 * Begins a pass for an output swapchain buffer. HDR passes use output-local
 * scratch storage instead of attaching one copy to every swapchain buffer.
 */
struct wlr_render_pass* fx_renderer_begin_output_buffer_pass(
    struct wlr_output* output, struct wlr_buffer* buffer, const struct wlr_buffer_pass_options* options
);

/**
 * Like the output pass above, but SDR also composes into owned scratch storage
 * so blur can sample current pixels without reimporting the output image.
 */
struct wlr_render_pass* fx_renderer_begin_offscreen_output_buffer_pass(
    struct wlr_output* output, struct wlr_buffer* buffer, const struct wlr_buffer_pass_options* options
);

//
// fx_texture
//

struct fx_texture_attribs {
  GLenum target; /* either GL_TEXTURE_2D or GL_TEXTURE_EXTERNAL_OES */
  GLuint tex;

  bool has_alpha;
};

struct wlr_texture* fx_texture_from_buffer(struct wlr_renderer* wlr_renderer, struct wlr_buffer* buffer);

void fx_texture_get_attribs(struct wlr_texture* texture, struct fx_texture_attribs* attribs);

#endif
