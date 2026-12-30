#ifndef UMBRIELFX_TYPES_SCENE_OUTPUT_H
#define UMBRIELFX_TYPES_SCENE_OUTPUT_H

#include "umbrielfx/types/wlr_scene.h"

/**
 * Set the SDR white level used for PQ input and output normalization.
 *
 * A value of zero selects the transfer function's default reference
 * luminance.
 */
void wlr_scene_output_set_sdr_white_level(struct wlr_scene_output* scene_output, float nits);

/**
 * Select the decoding curve for implicit SDR content and compositor colors on
 * PQ outputs. Supports sRGB and gamma 2.2, with gamma 2.2 as the default.
 * Explicit surface transfer functions and non-PQ outputs are unaffected.
 * Changes invalidate output caches and fully damage and schedule the output.
 * Returns false for an unsupported curve or allocation failure.
 */
bool wlr_scene_output_set_sdr_transfer_function(
    struct wlr_scene_output* scene_output, enum wlr_color_transfer_function transfer_function
);

/**
 * Set the HDR display white point from normalized sRGB-encoded RGB values.
 * The neutral value is {1, 1, 1}. Only PQ outputs are adjusted. The adjustment
 * changes the display transform, preserving HDR highlight range and leaving
 * the SDR capture view unchanged. A non-neutral adjustment requires composition
 * and software cursors. Changing the value fully damages and schedules output.
 */
void wlr_scene_output_set_hdr_white_point(struct wlr_scene_output* scene_output, const float srgb_white[3]);

/** Scene work pending independently of an output request such as a hardware cursor move. */
bool wlr_scene_output_needs_redraw(struct wlr_scene_output* scene_output);

/** Damage a box in wlr_output.events.damage coordinates. */
void wlr_scene_output_damage_box(struct wlr_scene_output* scene_output, const struct wlr_box* box);

/**
 * Begin a final full-output redraw without scene content, using the last
 * composition's color transform and the output's SDR decoding curve. The
 * caller must cover the entire buffer, submit the pass and commit the state.
 */
struct wlr_render_pass*
wlr_scene_output_begin_final_pass(struct wlr_scene_output* scene_output, struct wlr_output_state* state);

#endif
