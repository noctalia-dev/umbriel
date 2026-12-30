#ifndef FX_RENDER_PASS_H
#define FX_RENDER_PASS_H

#include <pixman.h>
#include <stdbool.h>
#include <umbrielfx/render/pass.h>
#include <wlr/render/interface.h>
#include <wlr/render/pass.h>
#include <wlr/util/box.h>

struct fx_render_texture_options fx_render_texture_options_default(const struct wlr_render_texture_options* base);

struct fx_render_rect_options fx_render_rect_options_default(const struct wlr_render_rect_options* base);

// Opens a pass on `buffer` in the current context. Submitting the pass restores `prev_ctx`; when this returns NULL
// the caller restores it.
struct fx_gles_render_pass* fx_begin_buffer_pass(
    struct fx_framebuffer* buffer, const struct wlr_egl_context* prev_ctx,
    const struct wlr_buffer_pass_options* options, struct fx_offscreen_buffers* output_buffers,
    enum wlr_color_transfer_function pq_sdr_transfer, bool offscreen_composition
);

// Records that `box` within `clip` was drawn, for the output transform and for the open capture.
void fx_pass_mark_updated(struct fx_gles_render_pass* pass, const struct wlr_box* box, const pixman_region32_t* clip);

#endif
