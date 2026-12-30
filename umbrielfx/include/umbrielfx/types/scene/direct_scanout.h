#ifndef UMBRIELFX_TYPES_SCENE_DIRECT_SCANOUT_H
#define UMBRIELFX_TYPES_SCENE_DIRECT_SCANOUT_H

#include <stdbool.h>

struct wlr_scene_buffer;
struct wlr_scene_output;

/** Whether a frame scanned a client buffer out directly, and if not, the first reason it could not. */
enum wlr_scene_direct_scanout_status {
  WLR_SCENE_DIRECT_SCANOUT_ACTIVE,
  // Turned off for the output, or for the scene through WLR_SCENE_DISABLE_DIRECT_SCANOUT.
  WLR_SCENE_DIRECT_SCANOUT_DISABLED,
  // Nothing on the output, or the one visible node is not a client buffer.
  WLR_SCENE_DIRECT_SCANOUT_NO_CANDIDATE,
  // More than one node is visible on the output and the topmost entry does not fully occlude the rest.
  WLR_SCENE_DIRECT_SCANOUT_COMPOSITED,
  WLR_SCENE_DIRECT_SCANOUT_EFFECTS,
  // A color transform, gamma LUT, HDR white point, or buffer color description needs conversion.
  WLR_SCENE_DIRECT_SCANOUT_COLOR,
  // An HDR output is being captured as SDR.
  WLR_SCENE_DIRECT_SCANOUT_CAPTURE,
  // An ancestor clip crops the buffer.
  WLR_SCENE_DIRECT_SCANOUT_CROPPED,
  WLR_SCENE_DIRECT_SCANOUT_TRANSFORM,
  // The frame also changes the mode, enabled state, or render format.
  WLR_SCENE_DIRECT_SCANOUT_MODESET,
  // Something holds the output's render lock, such as a capture or an animation.
  WLR_SCENE_DIRECT_SCANOUT_RENDER_LOCKED,
  WLR_SCENE_DIRECT_SCANOUT_SOFTWARE_CURSOR,
  // The backend test rejected the buffer, for instance its format or modifier.
  WLR_SCENE_DIRECT_SCANOUT_REJECTED,
  WLR_SCENE_DIRECT_SCANOUT_DEBUG_DAMAGE,
};

/**
 * Enable or disable direct scanout attempts for this scene output.
 *
 * Changing this fully damages and schedules the output.
 */
void wlr_scene_output_set_direct_scanout_enabled(struct wlr_scene_output* scene_output, bool enabled);

/**
 * The outcome of the latest frame's direct scanout attempt. Frames that change nothing keep the previous outcome.
 */
enum wlr_scene_direct_scanout_status
wlr_scene_output_direct_scanout_status(const struct wlr_scene_output* scene_output);

/**
 * The buffer the latest frame scanned out, or NULL. Valid only until the scene changes, so read it right after
 * wlr_scene_output_build_state().
 */
struct wlr_scene_buffer* wlr_scene_output_direct_scanout_buffer(const struct wlr_scene_output* scene_output);

#endif
