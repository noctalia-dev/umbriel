#ifndef TYPES_WLR_SCENE_H
#define TYPES_WLR_SCENE_H

#include "umbrielfx/types/wlr_scene.h"

struct wlr_scene* scene_node_get_root(struct wlr_scene_node* node);

void scene_node_get_size(struct wlr_scene_node* node, int* width, int* height);

void scene_surface_set_clip(struct wlr_scene_surface* surface, struct wlr_box* clip);

void scene_surface_set_scale(struct wlr_scene_surface* surface, double scale);

void scene_node_update_surface_opacity(struct wlr_scene_node* node);

void scene_subsurface_tree_set_point_accepts_input(
    struct wlr_scene_tree* tree, wlr_scene_buffer_point_accepts_input_func_t point_accepts_input
);

typedef bool (*scene_node_box_iterator_func_t)(
    struct wlr_scene_node* node, int sx, int sy, const pixman_region32_t* acc_clip, void* data
);

bool scene_nodes_in_box(
    struct wlr_scene_node* node, struct wlr_box* box, scene_node_box_iterator_func_t iterator, void* user_data
);

void scene_damage_outputs(struct wlr_scene* scene, const pixman_region32_t* damage);

void scene_node_bounds(struct wlr_scene_node* node, int x, int y, pixman_region32_t* visible);
void scene_node_exact_bounds(struct wlr_scene_node* node, int x, int y, pixman_region32_t* visible);

void scene_node_update(struct wlr_scene_node* node, pixman_region32_t* damage);

bool node_belongs_to(struct wlr_scene_node* node, struct wlr_scene_node* ancestor);

void scale_region(pixman_region32_t* region, float scale, bool round_up);

void output_to_buffer_coords(pixman_region32_t* damage, struct wlr_output* output);

void scene_output_damage(struct wlr_scene_output* scene_output, const pixman_region32_t* damage);

void scene_output_damage_whole(struct wlr_scene_output* scene_output);

bool region_touches_box(const pixman_region32_t* region, const struct wlr_box* box);

void scene_node_init(struct wlr_scene_node* node, enum wlr_scene_node_type type, struct wlr_scene_tree* parent);

void scene_update_region_collect(
    struct wlr_scene* scene, const pixman_region32_t* update_region, pixman_region32_t* visible_out
);

#endif
