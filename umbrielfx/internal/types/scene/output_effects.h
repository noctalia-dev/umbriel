#ifndef TYPES_SCENE_OUTPUT_EFFECTS_H
#define TYPES_SCENE_OUTPUT_EFFECTS_H

#include "types/scene/render.h"

struct scene_output_effects {
  struct wlr_addon addon;
  struct wlr_scene_output* output;
  struct wl_listener destroy;
  bool in_capture;
  bool capture_was_pending;
  float audio[FX_AUDIO_VALUES];
  struct fx_effect_shader* screen;
  struct fx_animation_parameters screen_parameters;
  struct fx_animation_history screen_history;
  struct fx_effect_shader* cursor;
  struct fx_animation_parameters cursor_parameters;
  struct fx_animation_history cursor_history;
  int cursor_radius;
  uint64_t motion_time;
  unsigned motion_count;
  struct {
    double x, y;
    uint64_t time;
  } motion[64];
  double pointer_x, pointer_y; // layout coordinates
  bool pointer_visible;        // shown and inside the output
  // Built-in magnifier, drawn last; inactive while zoom_factor <= 1.
  struct fx_effect_shader* zoom;
  struct fx_animation_history zoom_history;
  double zoom_factor;
  double zoom_u, zoom_v; // normalized over the output
};

struct scene_output_effects* scene_output_effects_get(struct wlr_scene_output* output, bool create);

void scene_reset_capture_histories(struct wlr_scene* scene, struct wlr_output* output);

struct wlr_box output_effects_cursor_box(const struct scene_output_effects* effects, int width, int height);

bool output_effects_active(const struct scene_output_effects* effects);

// Marks which effects draw in this frame's render list: persistent slots (and output effects) set
// `persistent_visible`, bounded transient slots set `transient_effects`. Returns whether an in-place slot is visible,
// the only thing that makes a pending capture differ from the display.
bool scene_entries_classify_effects(
    struct render_data* data, const struct scene_output_effects* output_effects, bool capture_pending
);
void render_output_effects(struct scene_output_effects* effects, const struct render_data* data);

// Magnifies what the target holds, software cursors included.
void render_output_zoom(struct scene_output_effects* effects, const struct render_data* data);

void output_effects_release_capture(struct wlr_scene_output* scene_output);

#endif
