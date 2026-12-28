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
};

struct scene_presentation scene_presentation_transform(struct wlr_scene_node* node);

struct wlr_fbox presentation_box(const struct wlr_box* box, const struct scene_presentation* map);

struct wlr_box presentation_bounds(const struct wlr_fbox* box, bool outward);

void scene_presentation_region(struct wlr_scene_node* node, pixman_region32_t* region, bool outward);

void scene_presentation_bounds(struct wlr_scene_node* node, struct wlr_box* box);

void transform_node_box(struct wlr_box* box, const struct render_data* data, struct wlr_scene_node* node);

struct wlr_fbox node_sampling_box(
    const struct wlr_box* box, const struct render_data* data, const struct scene_presentation* presentation
);

// Texture-local regions use static buffers' raster bounds or continuous
// buffers' fractional presentation bounds.
struct wlr_fbox node_region_sampling_box(
    const struct wlr_box* box, const struct render_data* data, struct wlr_scene_node* node, bool continuous
);

// Cached visibility uses enclosing logical pixels. Apply the actual clips at
// physical resolution so that fractional edges cannot leak into adjacent trees.
void scene_presentation_clip(struct wlr_scene_node* node, const struct render_data* data, pixman_region32_t* region);

void scene_buffer_sampling_source(
    const struct wlr_scene_buffer* scene_buffer, const struct wlr_texture* texture, struct wlr_box dst_box,
    enum wl_output_transform transform, struct wlr_fbox* src_out, struct wlr_fbox* sample_out
);

#endif
