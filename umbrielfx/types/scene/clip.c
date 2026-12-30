#include "types/scene/clip.h"

#include "types/scene/presentation.h"
#include "types/scene/update.h"
#include "types/wlr_scene.h"
#include "umbrielfx/types/scene/blur.h"
#include "umbrielfx/types/scene/clip.h"
#include "umbrielfx/types/wlr_scene.h"

#include <drm_fourcc.h>
#include <math.h>
#include <pixman.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/util/log.h>

// Per-tree clip, kept out of line: struct wlr_scene embeds wlr_scene_tree by
// value, so growing that struct would move every wlr_scene member that follows
// it out from under the scene helpers a compositor links from wlroots proper.
struct scene_tree_clip {
  struct wlr_addon addon;
  struct wlr_box box;
};

static void scene_tree_clip_addon_destroy(struct wlr_addon* addon) {
  struct scene_tree_clip* clip = wl_container_of(addon, clip, addon);
  wlr_addon_finish(&clip->addon);
  free(clip);
}

static const struct wlr_addon_interface scene_tree_clip_addon_impl = {
    .name = "scene_tree_clip",
    .destroy = scene_tree_clip_addon_destroy,
};

// NULL when the tree is unclipped. The impl doubles as the addon owner: there is
// exactly one clip per tree.
static struct scene_tree_clip* scene_tree_clip_try_get(struct wlr_scene_tree* tree) {
  struct wlr_addon* addon =
      wlr_addon_find(&tree->node.addons, &scene_tree_clip_addon_impl, &scene_tree_clip_addon_impl);
  if (addon == NULL) {
    return NULL;
  }

  struct scene_tree_clip* clip = wl_container_of(addon, clip, addon);
  return clip;
}

// An arbitrary clip is independent of a tree's rectangular clip, so callers can
// apply a shape without replacing the output or workspace containment scissor.
struct scene_node_clip {
  struct wlr_addon addon;
  pixman_region32_t region;
};

static void scene_node_clip_addon_destroy(struct wlr_addon* addon) {
  struct scene_node_clip* clip = wl_container_of(addon, clip, addon);
  wlr_addon_finish(&clip->addon);
  pixman_region32_fini(&clip->region);
  free(clip);
}

static const struct wlr_addon_interface scene_node_clip_addon_impl = {
    .name = "scene_node_clip",
    .destroy = scene_node_clip_addon_destroy,
};

static struct scene_node_clip* scene_node_clip_try_get(const struct wlr_scene_node* node) {
  struct wlr_addon* addon =
      wlr_addon_find((struct wlr_addon_set*)&node->addons, &scene_node_clip_addon_impl, &scene_node_clip_addon_impl);
  if (addon == NULL) {
    return NULL;
  }
  struct scene_node_clip* clip = wl_container_of(addon, clip, addon);
  return clip;
}

// Copies this node's combined clip in layout coordinates. Unlike an empty
// rectangle passed to the rectangular API, an empty region clips everything.
bool scene_node_logical_clip(struct wlr_scene_node* node, int lx, int ly, pixman_region32_t* region) {
  struct scene_node_clip* clip = scene_node_clip_try_get(node);
  struct scene_tree_clip* rectangle =
      node->type == WLR_SCENE_NODE_TREE ? scene_tree_clip_try_get(wlr_scene_tree_from_node(node)) : NULL;
  if (clip == NULL && rectangle == NULL) {
    return false;
  }
  if (clip != NULL) {
    pixman_region32_copy(region, &clip->region);
    if (rectangle != NULL) {
      pixman_region32_intersect_rect(
          region, region, rectangle->box.x, rectangle->box.y, rectangle->box.width, rectangle->box.height
      );
    }
  } else {
    pixman_region32_union_rect(
        region, region, rectangle->box.x, rectangle->box.y, rectangle->box.width, rectangle->box.height
    );
  }
  pixman_region32_translate(region, lx, ly);
  return true;
}

// The logical clip mapped through the node's fractional presentation, enclosing its edges.
bool scene_node_local_clip(struct wlr_scene_node* node, int lx, int ly, pixman_region32_t* region) {
  const bool clipped = scene_node_logical_clip(node, lx, ly, region);
  if (clipped) {
    scene_presentation_region(node, region, true);
  }
  return clipped;
}

// Seeds walks started below the scene root with every ancestor's clip.
bool scene_node_ancestor_clip(struct wlr_scene_node* node, int lx, int ly, pixman_region32_t* acc) {
  struct wlr_scene_tree* parent = node->parent;
  if (parent == NULL) {
    return false;
  }

  int plx = lx - node->x;
  int ply = ly - node->y;
  bool clipped = scene_node_ancestor_clip(&parent->node, plx, ply, acc);
  pixman_region32_t parent_clip;
  pixman_region32_init(&parent_clip);
  if (scene_node_local_clip(&parent->node, plx, ply, &parent_clip)) {
    if (clipped) {
      pixman_region32_intersect(acc, acc, &parent_clip);
    } else {
      pixman_region32_copy(acc, &parent_clip);
    }
    clipped = true;
  }
  pixman_region32_fini(&parent_clip);
  return clipped;
}
void wlr_scene_tree_set_clip(struct wlr_scene_tree* tree, const struct wlr_box* box) {
  struct wlr_box new_clip = box != NULL ? *box : (struct wlr_box){0};
  struct scene_tree_clip* clip = scene_tree_clip_try_get(tree);

  if (wlr_box_empty(&new_clip)) {
    if (clip == NULL) {
      return;
    }
    scene_tree_clip_addon_destroy(&clip->addon);
  } else if (clip != NULL) {
    if (wlr_box_equal(&clip->box, &new_clip)) {
      return;
    }
    clip->box = new_clip;
  } else {
    clip = calloc(1, sizeof(*clip));
    if (clip == NULL) {
      wlr_log(WLR_ERROR, "Failed to allocate scene tree clip");
      return;
    }
    clip->box = new_clip;
    wlr_addon_init(&clip->addon, &tree->node.addons, &scene_tree_clip_addon_impl, &scene_tree_clip_addon_impl);
  }

  scene_node_update(&tree->node, NULL);
}

bool wlr_scene_node_set_clip_region(struct wlr_scene_node* node, const pixman_region32_t* region) {
  struct scene_node_clip* clip = scene_node_clip_try_get(node);
  if (region == NULL) {
    if (clip == NULL) {
      return true;
    }
    scene_node_clip_addon_destroy(&clip->addon);
  } else {
    if (clip != NULL && pixman_region32_equal(&clip->region, region)) {
      return true;
    }
    pixman_region32_t copy;
    pixman_region32_init(&copy);
    if (!pixman_region32_copy(&copy, region)) {
      pixman_region32_fini(&copy);
      return false;
    }
    const bool had_clip = clip != NULL;
    if (clip == NULL) {
      clip = calloc(1, sizeof(*clip));
      if (clip == NULL) {
        pixman_region32_fini(&copy);
        return false;
      }
      pixman_region32_init(&clip->region);
      wlr_addon_init(&clip->addon, &node->addons, &scene_node_clip_addon_impl, &scene_node_clip_addon_impl);
    }
    pixman_region32_t previous = clip->region;
    clip->region = copy;
    int x, y;
    if (had_clip
        && node->type == WLR_SCENE_NODE_BLUR
        && wlr_scene_blur_from_node(node)->has_shell_material
        && wlr_scene_node_coords(node, &x, &y)
        && !scene_presentation_transform(node).active) {
      // The material owner damages the changed ink. Only the changed clip needs a visibility walk.
      pixman_region32_t added;
      pixman_region32_init(&added);
      pixman_region32_subtract(&added, region, &previous);
      pixman_region32_subtract(&previous, &previous, region);
      pixman_region32_union(&previous, &previous, &added);
      pixman_region32_fini(&added);
      pixman_region32_translate(&previous, x, y);
      scene_node_note_update(node);
      struct wlr_scene* scene = scene_node_get_root(node);
      if (scene->update_batch_depth > 0) {
        scene_batch_update(scene, &previous, &previous);
      } else {
        scene_update_region_collect(scene, &previous, NULL);
        scene_damage_outputs(scene, &previous);
      }
      pixman_region32_fini(&previous);
      return true;
    }
    pixman_region32_fini(&previous);
  }
  scene_node_update(node, NULL);
  return true;
}

const pixman_region32_t* wlr_scene_node_get_clip_region(const struct wlr_scene_node* node) {
  struct scene_node_clip* clip = scene_node_clip_try_get(node);
  return clip != NULL ? &clip->region : NULL;
}

// Client blur geometry is independent of the surface's material alpha.
struct scene_blur_region {
  struct wlr_addon addon;
  pixman_region32_t region;
  struct wlr_box source;
  struct wlr_texture* texture;
  struct wlr_fbox raster;
  struct wlr_box bounds, texture_box;
  struct wlr_renderer* renderer;
  struct wl_listener renderer_destroy;
};

static void blur_region_drop_texture(struct scene_blur_region* region) {
  if (region->renderer != NULL) {
    wl_list_remove(&region->renderer_destroy.link);
    region->renderer = NULL;
  }
  if (region->texture != NULL) {
    wlr_texture_destroy(region->texture);
    region->texture = NULL;
  }
}

static void blur_region_renderer_destroy(struct wl_listener* listener, void* data) {
  struct scene_blur_region* region = wl_container_of(listener, region, renderer_destroy);
  blur_region_drop_texture(region);
}

static void blur_region_destroy(struct wlr_addon* addon) {
  struct scene_blur_region* region = wl_container_of(addon, region, addon);
  blur_region_drop_texture(region);
  pixman_region32_fini(&region->region);
  wlr_addon_finish(addon);
  free(region);
}

static const struct wlr_addon_interface blur_region_impl = {
    .name = "scene_blur_region",
    .destroy = blur_region_destroy,
};

static struct scene_blur_region* blur_region_get(const struct wlr_scene_blur* blur) {
  struct wlr_addon* addon =
      wlr_addon_find((struct wlr_addon_set*)&blur->node.addons, &blur_region_impl, &blur_region_impl);
  if (addon == NULL) {
    return NULL;
  }
  struct scene_blur_region* region = wl_container_of(addon, region, addon);
  return region;
}

const pixman_region32_t* wlr_scene_blur_get_region(const struct wlr_scene_blur* blur) {
  const struct scene_blur_region* region = blur_region_get(blur);
  return region != NULL ? &region->region : NULL;
}

const struct wlr_box* scene_blur_region_source(const struct wlr_scene_blur* blur) {
  const struct scene_blur_region* region = blur_region_get(blur);
  return region != NULL ? &region->source : NULL;
}

bool wlr_scene_blur_set_region(
    struct wlr_scene_blur* blur, const pixman_region32_t* requested, const struct wlr_box* source
) {
  struct scene_blur_region* region = blur_region_get(blur);
  if (requested == NULL) {
    if (region == NULL) {
      return true;
    }
    blur_region_destroy(&region->addon);
  } else {
    if (source == NULL || wlr_box_empty(source)) {
      return false;
    }
    if (region != NULL && wlr_box_equal(source, &region->source) && pixman_region32_equal(requested, &region->region)) {
      return true;
    }
    pixman_region32_t copy;
    pixman_region32_init(&copy);
    if (!pixman_region32_intersect_rect(&copy, requested, source->x, source->y, source->width, source->height)) {
      pixman_region32_fini(&copy);
      return false;
    }
    if (region != NULL && wlr_box_equal(source, &region->source) && pixman_region32_equal(&copy, &region->region)) {
      pixman_region32_fini(&copy);
      return true;
    }
    if (region == NULL) {
      region = calloc(1, sizeof(*region));
      if (region == NULL) {
        pixman_region32_fini(&copy);
        return false;
      }
      pixman_region32_init(&region->region);
      wlr_addon_init(&region->addon, &blur->node.addons, &blur_region_impl, &blur_region_impl);
    }
    blur_region_drop_texture(region);
    pixman_region32_fini(&region->region);
    region->region = copy;
    region->source = *source;
  }
  scene_node_update(&blur->node, NULL);
  return true;
}

static int blur_region_edge(double edge, int start, int length) {
  return fmin(start + length, fmax(start, round(edge)));
}

// Map both the allocation bounds and each rectangle with the same texel rounding.
static pixman_box32_t blur_region_rect(
    const pixman_box32_t* rect, const struct wlr_box* source, const struct wlr_fbox* raster,
    const struct wlr_box* bounds
) {
  const double sx = raster->width / source->width;
  const double sy = raster->height / source->height;
  return (pixman_box32_t){
      .x1 = blur_region_edge(raster->x + (rect->x1 - (double)source->x) * sx, bounds->x, bounds->width),
      .y1 = blur_region_edge(raster->y + (rect->y1 - (double)source->y) * sy, bounds->y, bounds->height),
      .x2 = blur_region_edge(raster->x + (rect->x2 - (double)source->x) * sx, bounds->x, bounds->width),
      .y2 = blur_region_edge(raster->y + (rect->y2 - (double)source->y) * sy, bounds->y, bounds->height),
  };
}

struct wlr_texture* scene_blur_region_texture(
    struct wlr_scene_blur* blur, struct wlr_renderer* renderer, const struct wlr_fbox* raster,
    const struct wlr_box* bounds, struct wlr_box* box
) {
  struct scene_blur_region* region = blur_region_get(blur);
  if (region == NULL || wlr_box_empty(bounds) || pixman_region32_empty(&region->region)) {
    return NULL;
  }
  if (region->renderer == renderer
      && region->texture != NULL
      && wlr_fbox_equal(&region->raster, raster)
      && wlr_box_equal(&region->bounds, bounds)) {
    *box = region->texture_box;
    return region->texture;
  }

  pixman_box32_t ink = blur_region_rect(pixman_region32_extents(&region->region), &region->source, raster, bounds);
  if (ink.x2 <= ink.x1 || ink.y2 <= ink.y1) {
    return NULL;
  }
  // Interior edges filter into transparent padding. At the crop boundary GL_CLAMP_TO_EDGE
  // duplicates the last owned texel, even when snapping reaches past the source.
  ink.x1 -= ink.x1 > bounds->x;
  ink.y1 -= ink.y1 > bounds->y;
  ink.x2 += ink.x2 < bounds->x + bounds->width;
  ink.y2 += ink.y2 < bounds->y + bounds->height;
  const int width = ink.x2 - ink.x1;
  const int height = ink.y2 - ink.y1;
  if (width > INT32_MAX / 4 || (size_t)width > SIZE_MAX / 4 / height) {
    return NULL;
  }
  *box = (struct wlr_box){ink.x1, ink.y1, width, height};
  blur_region_drop_texture(region);
  uint32_t* pixels = calloc((size_t)box->width * box->height, sizeof(*pixels));
  if (pixels == NULL) {
    return NULL;
  }
  int count;
  const pixman_box32_t* rects = pixman_region32_rectangles(&region->region, &count);
  for (int i = 0; i < count; i++) {
    const pixman_box32_t rect = blur_region_rect(&rects[i], &region->source, raster, bounds);
    if (rect.x1 >= rect.x2 || rect.y1 >= rect.y2) {
      continue;
    }
    for (int y = rect.y1; y < rect.y2; y++) {
      const size_t offset = (size_t)(y - box->y) * width + (rect.x1 - box->x);
      memset(pixels + offset, 255, (size_t)(rect.x2 - rect.x1) * sizeof(*pixels));
    }
  }
  region->texture =
      wlr_texture_from_pixels(renderer, DRM_FORMAT_ABGR8888, box->width * 4, box->width, box->height, pixels);
  free(pixels);
  if (region->texture != NULL) {
    region->texture_box = *box;
    region->bounds = *bounds;
    region->raster = *raster;
    region->renderer = renderer;
    region->renderer_destroy.notify = blur_region_renderer_destroy;
    wl_signal_add(&renderer->events.destroy, &region->renderer_destroy);
  }
  return region->texture;
}
