#ifndef TYPES_SCENE_LIVE_BLUR_CACHE_H
#define TYPES_SCENE_LIVE_BLUR_CACHE_H

#include "types/scene/render.h"

#include <pixman.h>
#include <stdbool.h>
#include <stdint.h>
#include <umbrielfx/render/pass.h>
#include <umbrielfx/types/fx/blur_data.h>
#include <wlr/util/box.h>

struct fx_gles_render_pass;
struct fx_offscreen_buffers;
struct wlr_scene;
struct wlr_scene_blur;
struct wlr_scene_output;

// A live blur node blurs what is drawn beneath it. While nothing beneath it changes within the blur's reach, the
// half-resolution level blurred in an earlier frame still holds, and the node composites that level again instead
// of blurring. Each output tracks the live blur nodes it draws; the renderer keeps their texels in one buffer.
struct live_blur_cache_entry {
  struct wlr_scene_blur* blur;
  // What the kept texels were blurred for: the node's output-local logical box, the output geometry and the
  // blur's passes and radius. Any change drops the kept pixels.
  struct wlr_box box;
  // The nodes beneath within reach, in drawing order (entries_beneath_key).
  uint64_t beneath;
  float scale;
  enum wl_output_transform transform;
  int trans_width, trans_height;
  int num_passes;
  float radius;
  // Generation of the renderer's kept level these pixels were stored in.
  uint64_t generation;
  // Pixels (buffer coordinates) whose kept blur matches what is beneath them now.
  pixman_region32_t valid;
  // This frame composites the kept level: set while planning the frame's damage.
  bool reuse;
  // No frame has composited the last store yet.
  bool store_unused;
  // Stores in a row that the node blurred again before any frame composited them.
  uint32_t wasted_stores;
  // Blurring draws left before a node whose stores go to waste stores again.
  uint32_t store_pause;
};

struct scene_live_blur_cache {
  struct live_blur_cache_entry* entries;
  size_t count;
  size_t capacity;
  // Live blur draws that composited a kept level, for tests.
  size_t reuses;
};

// What drawing one live blur node this frame does with the kept level.
struct live_blur_cache_draw {
  struct scene_live_blur_cache* cache;
  struct live_blur_cache_entry* entry;
  enum fx_live_blur_cache mode;
  // STORE: the pixels the blur makes final this frame, and the level texels they read.
  pixman_region32_t pixels;
  pixman_region32_t texels;
  bool stored;
};

// Damage reached the output. Kept blur that reads damaged pixels is stale, unless the scene's damage source is
// the blur node itself or a node drawn above it: neither is part of what the blur samples.
void scene_live_blur_cache_damage(struct wlr_scene_output* scene_output, const pixman_region32_t* damage);

// The blur node is going away: no output may keep an entry for it.
void scene_live_blur_cache_forget(struct wlr_scene* scene, struct wlr_scene_blur* blur);

void scene_live_blur_cache_destroy(struct wlr_scene_output* scene_output);

// Starts a frame. A frame that cannot track its backdrop (effects, captures, debug damage) drops every kept pixel:
// it may change what blur nodes sample without damage that says so. A blur node the frame does not list is fully
// covered or hidden: changes beneath it are culled and damage nothing, so its entry is removed, which also leaves the
// slot to a visible node.
void scene_live_blur_cache_begin_frame(const struct render_data* data);

// Drops every kept pixel of the output, as for damage of unknown origin covering all of it.
void scene_live_blur_cache_reset(struct wlr_scene_output* scene_output);

// The entry of a live blur node drawn on data's output this frame, with its kept pixels dropped if what they were
// blurred for changed. NULL when the frame does not track live blur or the node is not tracked.
struct live_blur_cache_entry* scene_live_blur_cache_entry(
    const struct render_data* data, struct wlr_scene_blur* blur, const struct blur_data* effective
);

// The entry of a live blur node this frame plans to composite from kept pixels, or NULL.
struct live_blur_cache_entry* scene_live_blur_cache_reused(const struct render_data* data, struct wlr_scene_blur* blur);

// Whether opaque content covers part of what `pixels` of the blur node at `index` sample, directly or through live
// blurs beneath it. It culls what lies beneath it, so a blur reads the previous frame there. The next redraw corrects
// that, but a kept blur would hold on to it.
bool scene_live_blur_cache_covered(const struct render_data* data, int index, const pixman_region32_t* pixels);

// Plans how the blur node about to be drawn with `options` uses the kept level, and sets the options for it.
// `render_region` is what the node draws this frame, in buffer coordinates.
void scene_live_blur_cache_begin_draw(
    const struct render_data* data, struct fx_gles_render_pass* pass, struct wlr_scene_blur* blur,
    const pixman_region32_t* render_region, struct fx_render_blur_pass_options* options,
    struct live_blur_cache_draw* draw
);
void scene_live_blur_cache_end_draw(struct fx_gles_render_pass* pass, struct live_blur_cache_draw* draw);

#endif
