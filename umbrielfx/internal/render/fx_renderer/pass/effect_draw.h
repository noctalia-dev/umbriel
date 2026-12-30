#ifndef UMBRIELFX_RENDER_PASS_EFFECT_DRAW_H
#define UMBRIELFX_RENDER_PASS_EFFECT_DRAW_H

#include <pixman.h>
#include <stdbool.h>
#include <wlr/util/box.h>

struct fx_effect_composite;
struct fx_gles_render_pass;
struct wlr_texture;

// Where one run of a composite's program reads and writes. The composite
// supplies the program and its other inputs; its boxes and clips are not used.
struct fx_effect_draw {
  struct wlr_texture* texture;
  struct wlr_box source_box;            // region of `texture` that maps onto `box`
  struct wlr_texture* previous_texture; // the program's previous result; NULL samples `texture`
  struct wlr_box box;                   // drawn box in the target
  const pixman_region32_t* clip;
  const float* projection;
  bool blend;
  bool mark_updated;
};

// Runs the program into the bound framebuffer.
void fx_effect_draw(
    struct fx_gles_render_pass* pass, const struct fx_effect_composite* composite, const struct fx_effect_draw* draw
);

// Buffer pixels per logical pixel.
float fx_effect_box_scale(const struct wlr_box* box, const struct wlr_box* logical_box);
// Grows the node boxes by `expand` logical pixels on every side.
void fx_effect_expand_boxes(struct wlr_box* box, struct wlr_box* logical_box, int expand);

#endif
