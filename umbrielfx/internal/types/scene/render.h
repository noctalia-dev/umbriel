#ifndef TYPES_SCENE_RENDER_H
#define TYPES_SCENE_RENDER_H

#include "render/fx_renderer/animation_history.h"
#include "umbrielfx/render/effect.h"
#include "umbrielfx/types/wlr_scene.h"

struct scene_animation;

struct render_data {
  enum wl_output_transform transform;
  float scale;
  struct wlr_box logical;
  int trans_width, trans_height;
  // Physical translation into a capture, applied after output scaling/rotation.
  int capture_x, capture_y;
  bool full_capture;
  float audio[FX_AUDIO_VALUES];

  struct wlr_scene_output* output;
  bool hdr;

  struct wlr_render_pass* render_pass;
  pixman_region32_t damage;
  struct render_list_entry* entries;
  int entry_count;
  bool shadow_capture;
  bool suppress_sample;
  // Rendering an unfiltered effect capture: in-place slots do not run and
  // capture composites use the capture role's history.
  bool effect_capture;
  bool include_capture_effects;
  // An earlier composition this frame emitted output_sample.
  bool sampled_earlier;
  bool capture_exclusion;
  // Replay native lower layers for blur without sampling or advancing feedback.
  const void* backdrop_group;
  const void* workspace_group;
  bool workspace_second, workspace_same;
  // The scene's effect state for this frame, NULL when it has none. Nothing may
  // add or remove slots while entries render: output_sample listeners run then.
  struct scene_effects* effects;
  // A transient effect draws on this output this frame: any scene-wide one, or a bounded one in the render list.
  bool transient_effects;
  // A persistent effect draws on this output this frame: veto scanout and keep effect buffers.
  bool persistent_visible;
  bool has_optimized_blur_consumer;
  // This frame tracks live blur levels kept from earlier frames (see live_blur_cache.h).
  bool live_blur_cache;
  // What kept blurs hide of the entries after `covered_marker`, in output buffer coordinates. NULL hides nothing.
  const pixman_region32_t* covered;
  const struct render_list_entry* covered_marker;
};

void transform_output_box(struct wlr_box* box, const struct render_data* data);

void scale_output_box(struct wlr_box* box, const struct render_data* data);

struct render_list_entry {
  struct wlr_scene_node* node;
  bool highlight_transparent_region;
  int x, y;
  // Separate capture visibility; NULL uses the display's cached region.
  pixman_region32_t* capture_visible;
};

void logical_to_buffer_coords(pixman_region32_t* region, const struct render_data* data, bool round_up);

const void* workspace_group(struct wlr_scene_node* node);

bool workspace_repeated(struct wlr_scene_node* node, const struct render_data* data);

bool excluded_from_backdrop(struct wlr_scene_node* node, const void* group);

void scene_entry_render(struct render_list_entry* entry, const struct render_data* data);

bool animation_effect_box(struct scene_animation* animation, const struct render_data* data, struct wlr_box* box);

void render_background(
    struct wlr_render_pass* render_pass, const struct wlr_scene* scene, const struct wlr_buffer* buffer,
    const pixman_region32_t* clip, enum wlr_render_blend_mode blend_mode
);

void logical_to_buffer_pixel_centers(
    pixman_region32_t* region, const struct render_data* data, const struct wlr_box* surface, bool independent
);

struct wlr_texture* scene_buffer_get_texture(struct wlr_scene_buffer* scene_buffer, struct wlr_renderer* renderer);

bool scene_blur_node_effective(struct wlr_scene* scene, const struct wlr_scene_blur* blur, struct blur_data* effective);

bool node_in_drag_animation(struct wlr_scene_node* node);

// Whether a render-list entry drawn above entry `index` is opaque somewhere in `area` (buffer coordinates).
bool scene_entries_opaque_above(const struct render_data* data, int index, const pixman_region32_t* area);
// Identifies the render list entries drawn beneath entry `index` whose visible regions come within `reach` buffer
// pixels of its own, in drawing order.
uint64_t scene_entries_beneath_key(const struct render_data* data, int index, int reach);

void render_workspace_scene(const struct wlr_scene_output_state_options* options, const struct render_data* data);

bool scene_node_invisible(struct wlr_scene_node* node);

#endif
