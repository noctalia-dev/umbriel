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

// Tracked renderer-owned payloads, excluding swapchains, allocator alignment
// and driver overhead. Read-only diagnostics shared by tests and profiling.
struct fx_renderer_stats {
  uint64_t alloc_count;
  uint64_t live_scratch_bytes;
  uint64_t live_cache_bytes;
};
struct fx_renderer_stats fx_renderer_get_stats(struct wlr_renderer* renderer);

// Opt-in diagnostic timestamps on existing render timers. These are GPU timeline
// intervals, including submission gaps, not exclusive shader-busy counters.
enum fx_render_stage {
  FX_RENDER_STAGE_BACKDROP,
  FX_RENDER_STAGE_BLUR,
  FX_RENDER_STAGE_MATERIAL,
  FX_RENDER_STAGE_COMPOSITE,
  FX_RENDER_STAGE_COUNT,
};
struct fx_render_stage_times {
  uint64_t nanoseconds[FX_RENDER_STAGE_COUNT];
  uint32_t calls[FX_RENDER_STAGE_COUNT];
};
void fx_renderer_set_stage_profiling(struct wlr_renderer* renderer, bool enabled);
// Nonblocking: false means disabled, unavailable, disjoint or truncated. The
// output is only valid on success. BACKDROP contains the other stages; do not
// add it to them. BLUR also includes background-cache builds outside BACKDROP.
bool fx_render_timer_get_stage_times(struct wlr_render_timer* timer, struct fx_render_stage_times* times);

struct wlr_renderer* fx_renderer_create_with_drm_fd(int drm_fd);
/* Creates through GBM without enumerating EGL devices. */
struct wlr_renderer* fx_renderer_create_with_drm_fd_gbm(int drm_fd);
struct wlr_renderer* fx_renderer_create(struct wlr_backend* backend);

struct fx_renderer* fx_get_renderer(struct wlr_renderer* wlr_renderer);

bool fx_renderer_check_ext(struct wlr_renderer* renderer, const char* ext);
bool fx_renderer_ignores_implicit_fences(struct wlr_renderer* renderer);
/**
 * Enables the NVIDIA GPU completion wait for output passes without an explicit
 * synchronization timeline. Enabled by default; capture synchronization is independent.
 */
void fx_renderer_set_nvidia_sync_workaround(struct wlr_renderer* renderer, bool enabled);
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
