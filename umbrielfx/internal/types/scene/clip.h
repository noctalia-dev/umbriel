#ifndef TYPES_SCENE_CLIP_H
#define TYPES_SCENE_CLIP_H

#include "umbrielfx/types/wlr_scene.h"

struct wlr_scene_blur;

bool scene_node_logical_clip(struct wlr_scene_node* node, int lx, int ly, pixman_region32_t* region);

bool scene_node_local_clip(struct wlr_scene_node* node, int lx, int ly, pixman_region32_t* region);

bool scene_node_ancestor_clip(struct wlr_scene_node* node, int lx, int ly, pixman_region32_t* acc);

const struct wlr_box* scene_blur_region_source(const struct wlr_scene_blur* blur);

struct wlr_texture* scene_blur_region_texture(
    struct wlr_scene_blur* blur, struct wlr_renderer* renderer, const struct wlr_fbox* raster,
    const struct wlr_box* bounds, struct wlr_box* box
);

#endif
