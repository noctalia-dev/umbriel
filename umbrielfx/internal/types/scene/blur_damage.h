#ifndef TYPES_SCENE_BLUR_DAMAGE_H
#define TYPES_SCENE_BLUR_DAMAGE_H

#include "types/scene/render.h"

struct fx_gles_render_pass;
struct fx_offscreen_buffers;

struct scene_blur_usage {
  bool has_consumer;
  bool has_live_consumer;
  bool has_optimized_consumer;
  bool has_partial_optimized;
  bool has_optimized_marker;
  bool has_dirty_optimized_marker;
};

struct scene_blur_usage scene_entries_classify_blur(
    struct wlr_scene* scene, const struct scene_effects* effects, const struct render_list_entry* entries, int count
);

bool blur_samples_composition(
    struct wlr_scene_output* scene_output, struct wlr_buffer* buffer, const struct scene_blur_usage* usage, bool linear,
    bool reads_composition
);

bool scene_output_prepare_blur_damage(
    struct wlr_scene_output* scene_output, struct wlr_output_state* state, struct wlr_buffer* buffer,
    struct fx_gles_render_pass* fx_pass, struct render_data* data, const struct scene_blur_usage* blur_usage,
    struct fx_offscreen_buffers* fbos, bool rebuild_optimized_blur, const struct wlr_box* rebuild_box,
    bool blur_composition
);

bool scene_output_mark_optimized_blur_dirty(
    const struct wlr_box* output_box, struct wlr_scene_node* node, bool emit_damage, struct wlr_box* dirty_bounds
);

// Finds what kept blurs hide of the layers below their marker, which those
// layers and the background clear can then skip. Blurs and in-place effects that
// read the live target keep everything within their reach. Returns the marker's entry, or
// NULL when nothing is hidden, as on SDR output.
const struct render_list_entry* scene_output_covered_bottom(
    const struct render_data* data, const struct scene_blur_usage* usage, const struct fx_gles_render_pass* pass,
    pixman_region32_t* covered
);

#endif
