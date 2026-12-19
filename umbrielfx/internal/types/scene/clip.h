#ifndef TYPES_SCENE_CLIP_H
#define TYPES_SCENE_CLIP_H

#include "umbrielfx/types/wlr_scene.h"

bool scene_node_logical_clip(struct wlr_scene_node* node, int lx, int ly, pixman_region32_t* region);

bool scene_node_local_clip(struct wlr_scene_node* node, int lx, int ly, pixman_region32_t* region);

bool scene_node_ancestor_clip(struct wlr_scene_node* node, int lx, int ly, pixman_region32_t* acc);

struct wlr_texture* scene_blur_region_texture(
    struct wlr_scene_blur* blur, struct wlr_renderer* renderer, const struct wlr_fbox* raster,
    const struct wlr_fbox* clamp, const struct wlr_box* node_box, struct wlr_fbox* box
);

bool scene_blur_has_region(const struct wlr_scene_blur* blur);

#endif
