#ifndef _FX_OFFSCREEN_BUFFERS_H
#define _FX_OFFSCREEN_BUFFERS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <umbrielfx/render/effect.h>
#include <wlr/types/wlr_output.h>
#include <wlr/util/addon.h>

struct fx_framebuffer;

#define FX_OFFSCREEN_IDLE_FRAME_LIMIT 2
#define FX_SCRATCH_IDLE_FRAME_LIMIT 8
// The buffers leased by the last frame that leased any scratch, and those of
// the largest such frame since, stay this many idle frames, so an effect that
// pauses (blur redrawn only on some frames while the pointer moves, or another
// effect's smaller buffers in between) reuses them instead of reallocating its
// whole chain. Only frames that end through fx_scratch_end_frame count: a still
// output, or a frame presented again without composing, keeps them as long as
// it stays still. The limit is hysteresis in rendered frames, not a duration.
#define FX_SCRATCH_WORKING_SET_IDLE_FRAME_LIMIT 600
// Per-output cap on scratch outside the working set kept idle beyond
// FX_OFFSCREEN_IDLE_FRAME_LIMIT.
#define FX_SCRATCH_IDLE_BUDGET_BYTES (32ull * 1024 * 1024)

// A single leased or idle transient framebuffer in fx_scratch_pool.
struct fx_scratch_entry {
  struct fx_framebuffer* fb;
  int width;
  int height;
  uint32_t drm_format;
  bool in_use;
  uint32_t idle_frames;
  // Leased by the last frame that leased any scratch.
  bool working_set;
  // Leased by the frame that leased the most scratch bytes among those since
  // the previous such set retired.
  bool peak_set;
};

// Per-output pool of transient offscreen framebuffers keyed by (width, height, drm_format).
struct fx_scratch_pool {
  struct fx_scratch_entry* entries;
  size_t count;
  size_t capacity;
  // Bytes of the peak set's remaining buffers.
  uint64_t peak_bytes;
};

/**
 * Per-output renderer framebuffers. Transient buffers are leased from the
 * scratch pool and aged out when idle; persistent caches are evicted when
 * unused for consecutive frames or when the output goes away.
 */
struct fx_offscreen_buffers {
  struct wl_list link; // fx_renderer.offscreen_buffers
  struct wlr_addon addon;
  struct fx_renderer* renderer;
  // Allocator of the output the buffers belong to
  struct wlr_allocator* allocator;

  // Nearest-filtered spectrum, allocated only for an audio-reading shader.
  unsigned audio_texture;
  uint8_t audio_bands[FX_AUDIO_BANDS];

  // Encoded SDR composition shared by blur frames.
  struct fx_framebuffer* sdr_composition_buffer;
  bool sdr_composition_valid;

  // Linear-light composition target shared by the output swapchain
  struct fx_framebuffer* blend_buffer;
  bool blend_valid;
  uint64_t blend_generation;
  // sdr_tf the blend buffer was last composited with
  enum wlr_color_transfer_function blend_sdr_tf;
  // SDR view shared by capture of an HDR output, encoded with the pass sdr_tf
  struct fx_framebuffer* sdr_capture_buffer;
  uint64_t sdr_capture_generation;

  // Contains the blurred background for tiled windows
  struct fx_framebuffer* optimized_blur_buffer;
  // Full-resolution source dimensions that produced optimized_blur_buffer
  int optimized_blur_source_width;
  int optimized_blur_source_height;
  // Whether the optimized blur buffers hold a completed render
  bool optimized_blur_valid;
  // sdr_tf the optimized blur buffers were rendered in linear light with, or 0
  // when they hold encoded values
  enum wlr_color_transfer_function optimized_blur_sdr_tf;
  // Contains the non-blurred background for tiled windows. Used for blurring
  // optimized surfaces with an alpha.
  struct fx_framebuffer* optimized_no_blur_buffer;
  uint32_t optimized_blur_idle_frames;
  uint32_t optimized_no_blur_idle_frames;

  // Half-resolution blur levels kept for live blur nodes whose backdrop has not changed since. One buffer holds
  // every node's texels; the scene tracks which pixels each node's texels are current for. A new generation
  // starts with every (re)allocation and when the buffer is dropped, so texels stored before are never used.
  // It ages like the scratch working set, in fx_scratch_end_frame and fx_renderer_retire_output_scratch, and
  // never counts toward FX_SCRATCH_IDLE_BUDGET_BYTES; a frame that stores into it or composites from it holds it
  // like a lease.
  struct fx_framebuffer* live_blur_level;
  uint64_t live_blur_generation;
  uint32_t live_blur_idle_frames;
  bool live_blur_used;

  // Per-output transient scratch FBO pool
  struct fx_scratch_pool scratch;
};

struct fx_framebuffer*
fx_scratch_acquire(struct fx_offscreen_buffers* fbos, int width, int height, uint32_t drm_format);
void fx_scratch_release(struct fx_offscreen_buffers* fbos, struct fx_framebuffer* fb);
void fx_scratch_end_frame(struct fx_offscreen_buffers* fbos, uint32_t max_idle_frames);

bool fx_offscreen_buffers_age_optimized_blur(
    struct fx_offscreen_buffers* fbos, bool used_blur, bool used_no_blur, uint32_t max_idle_frames
);

// Marks the live blur level used by the current frame.
void fx_offscreen_buffers_use_live_blur(struct fx_offscreen_buffers* fbos);

void fx_offscreen_buffers_destroy(struct fx_offscreen_buffers* fbos);
// Non-allocating lookup; returns NULL if the output has no offscreen buffers yet.
struct fx_offscreen_buffers* fx_offscreen_buffers_lookup(struct wlr_output* output);
struct fx_offscreen_buffers* fx_offscreen_buffers_try_get(struct wlr_output* output);
void fx_offscreen_buffers_invalidate_blend(struct wlr_output* output);

#endif
