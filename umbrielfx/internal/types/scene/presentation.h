#ifndef TYPES_SCENE_PRESENTATION_H
#define TYPES_SCENE_PRESENTATION_H

#include "types/scene/render.h"
#include "umbrielfx/types/wlr_scene.h"

#include <pixman.h>

// Composed map from logical to presented layout coordinates.
struct scene_presentation {
  double x, y, scale_x, scale_y;
  // Ancestor clips still transform when a child's correction cancels their map.
  bool active;
  // True only when every active transform in the chain is a rigid translation.
  bool rigid;
};

struct scene_presentation scene_presentation_transform(struct wlr_scene_node* node);

struct wlr_fbox presentation_box(const struct wlr_box* box, const struct scene_presentation* map);

struct wlr_box presentation_bounds(const struct wlr_fbox* box, bool outward);

void scene_presentation_region(struct wlr_scene_node* node, pixman_region32_t* region, bool outward);

void scene_presentation_bounds(struct wlr_scene_node* node, struct wlr_box* box);
void scene_presentation_exact_bounds(struct wlr_scene_node* node, struct wlr_box* box);

void scale_independent_box(struct wlr_box* box, const struct render_data* data);

// Like logical_to_buffer_coords, but a physical pixel belongs to the result only when its center lies inside the
// region: each edge rounds to the nearest pixel instead of outward.
void logical_to_buffer_pixel_centers(
    pixman_region32_t* region, const struct render_data* data, const struct wlr_box* surface, bool independent
);
void transform_node_box(struct wlr_box* box, const struct render_data* data, struct wlr_scene_node* node);

struct wlr_fbox node_sampling_box(
    const struct wlr_box* box, const struct render_data* data, const struct scene_presentation* presentation
);

// Cached visibility uses enclosing logical pixels. Apply the actual clips at
// physical resolution so that fractional edges cannot leak into adjacent trees.
void scene_presentation_clip(struct wlr_scene_node* node, const struct render_data* data, pixman_region32_t* region);

void scene_buffer_sampling_source(
    const struct wlr_scene_buffer* scene_buffer, struct wlr_box dst_box, enum wl_output_transform transform,
    struct wlr_fbox* src_out, struct wlr_fbox* sample_out
);

#endif
