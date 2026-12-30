#ifndef UMBRIELFX_RENDER_PASS_CAPTURE_H
#define UMBRIELFX_RENDER_PASS_CAPTURE_H

#include <stdbool.h>
#include <wlr/util/box.h>

struct fx_framebuffer;
struct fx_gles_render_pass;
struct fx_render_blur_pass_options;
struct wlr_texture;

// Redirects the pass into a leased scratch buffer over `box`, in the current target's pixels. On failure the target
// stays current and the pass's effects are marked failed.
bool fx_pass_push_capture(struct fx_gles_render_pass* pass, const struct wlr_box* box, bool group);
// Restores the parent target and returns the capture's texture, which the caller destroys. The scratch buffer
// returns to the pool but keeps its pixels until the next lease.
struct wlr_texture* fx_pass_pop_capture(struct fx_gles_render_pass* pass);
// As fx_pass_pop_capture, but the scratch lease passes to the caller.
struct wlr_texture* fx_pass_pop_capture_buffer(struct fx_gles_render_pass* pass, struct fx_framebuffer** out_fb);

// The composition a blur under the open captures must sample. A leased result goes back through fx_scratch_release.
struct fx_framebuffer* fx_pass_compose_backdrop(
    struct fx_gles_render_pass* pass, const struct fx_render_blur_pass_options* fx_options, int padding,
    bool* out_leased
);

#endif
