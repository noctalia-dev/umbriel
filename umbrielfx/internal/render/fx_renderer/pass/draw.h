#ifndef UMBRIELFX_RENDER_PASS_DRAW_H
#define UMBRIELFX_RENDER_PASS_DRAW_H

#include <GLES2/gl2.h>
#include <pixman.h>
#include <stdbool.h>
#include <stdint.h>
#include <wayland-server-protocol.h>
#include <wlr/render/pass.h>
#include <wlr/util/box.h>

struct fx_corner_fradii;
struct fx_gles_render_pass;
struct fx_render_texture_options;

// Draws `box` within `clip` with the program in use. Returns the number of pixels drawn.
uint64_t fx_draw_quads(const struct wlr_box* box, const pixman_region32_t* clip, GLint attrib);
void fx_draw_set_projection(GLint loc, const float proj[9], const struct wlr_box* box);
void fx_draw_make_tex_matrix(float tex_matrix[9], enum wl_output_transform trans, const struct wlr_fbox* box);
void fx_draw_set_tex_matrix(GLint loc, enum wl_output_transform trans, const struct wlr_fbox* box);
void fx_draw_set_blending(enum wlr_render_blend_mode mode);

// Binds the options' region mask to texture unit 3; the program must be in use.
void fx_draw_bind_region_mask(
    const struct fx_render_texture_options* options, GLint enabled, GLint sampler, GLint matrix
);
void fx_draw_unbind_region_mask(const struct fx_render_texture_options* options);

// Narrows `clip_region` to the inside of a rounded box, or to everything but the part certainly inside it.
// False, changing nothing, when the box is empty.
bool fx_draw_clip_region(
    pixman_region32_t* clip_region, const struct wlr_box* clipped_region_box, const struct fx_corner_fradii* corners,
    bool inside
);

// The pass projection and viewport replaced while drawing to a larger offscreen target.
struct fx_draw_viewport {
  bool active;
  int saved_w;
  int saved_h;
  float saved_projection[9];
};

struct fx_draw_viewport fx_draw_viewport_begin(struct fx_gles_render_pass* pass, int width, int height);
void fx_draw_viewport_end(struct fx_gles_render_pass* pass, const struct fx_draw_viewport* vp);

#endif
