#ifndef SCENE_FX_RENDER_PASS_H
#define SCENE_FX_RENDER_PASS_H

#include "render/egl.h"
#include "render/tracy.h"
#include "types/fx/clipped_region.h"

#include <GLES2/gl2.h>
#include <stdbool.h>
#include <umbrielfx/render/effect.h>
#include <umbrielfx/render/fx_renderer/fx_offscreen_buffers.h>
#include <wlr/render/color.h>
#include <wlr/render/interface.h>
#include <wlr/render/pass.h>
#include <wlr/render/swapchain.h>

struct fx_gles_render_pass {
  struct wlr_render_pass base;
  struct fx_framebuffer* buffer;
  struct fx_framebuffer* output_buffer;
  float projection_matrix[9];
  struct wlr_egl_context prev_ctx;
  struct fx_render_timer* timer;
  struct wlr_drm_syncobj_timeline* signal_timeline;
  uint64_t signal_point;
  // A client reads the target right after submit (capture destinations).
  bool implicit_sync_target;
  // A composed output swapchain buffer, rather than an internal or capture target.
  bool output_target;
  bool has_color_transform;
  // SDR blur samples this target.
  bool offscreen_composition;
  struct wlr_color_transform* color_transform;
  struct fx_offscreen_buffers* output_buffers;
  float output_matrix[9];
  enum wlr_color_transfer_function output_tf;
  // Curve of SDR content (untagged or sRGB-tagged buffers, compositor colors)
  // in this pass. A PQ or gamma 2.2 target decodes it with gamma 2.2, the curve
  // SDR content is authored for; any other target keeps sRGB. Without a color
  // transform it is also the target encoding.
  enum wlr_color_transfer_function sdr_tf;
  GLuint output_lut;
  float output_lut_dim;
  GLuint output_icc_lut;
  float output_icc_lut_dim;
  pixman_region32_t updated_region;
  // A new, resized or invalidated shared composition target needs every pixel initialized.
  bool needs_full_damage;
  // Set while an add_* call renders into an offscreen buffer instead of the
  // pass target, so it must not extend updated_region.
  bool suppress_updated;
  // Set while drawing to a scratch target or stencil mask so capture-cleanliness
  // tracking does not treat internal passes as visible draws in the active capture.
  bool suppress_capture_draws;
  // Reject the frame instead of displaying a partially applied animation.
  bool require_animation_success;
  bool animation_failed;
  bool capture_blocked;

  // The region where there's blur
  pixman_region32_t blur_padding_region;
  bool has_blur;
  bool skip_optimized_no_blur;
  bool defer_scratch_retirement;
  // Contains output-specific framebuffers.
  // NULL when no advanced effects like blur is being used in the current pass.
  // Call `fx_render_pass_init_offscreen_buffers` to use advanced effects.
  struct fx_offscreen_buffers* fx_offscreen_buffers;
  struct fx_framebuffer* blur_saved_pixels_buffer;
  unsigned animation_depth;
  struct wlr_texture* workspace_incoming; // bound only while compositing a workspace pair
  // A scratch backdrop beneath an isolated subtree, excluded from composition.
  unsigned isolation_depth;
  bool isolation_content;
  struct fx_framebuffer* animation_buffers[FX_ANIMATION_DEPTH];
  struct fx_framebuffer* animation_parents[FX_ANIMATION_DEPTH];
  struct wlr_texture* animation_textures[FX_ANIMATION_DEPTH];
  bool animation_suppress[FX_ANIMATION_DEPTH];
  bool animation_has_draws[FX_ANIMATION_DEPTH];
  struct wlr_box animation_boxes[FX_ANIMATION_DEPTH];
  struct fx_framebuffer* shadow_caster_fb;
  // One past the capture index of the open group capture, or 0.
  unsigned group_depth;
  struct wl_list animation_history_updates;
  // The target's unfiltered composition was copied into the output buffer's
  // effect capture; it becomes readable once the pass submits.
  bool effect_capture_saved;
#ifdef TRACY_ENABLE
  // Spans the pass's GPU work from begin to the end of submit's commands.
  struct tracy_gpu_zone_context frame_gpu_zone;
#endif
};

bool fx_render_pass_begin_animation(struct fx_gles_render_pass* pass);
// Opens a node-scoped capture over `box` in parent buffer pixels; callers must
// translate subtree draws and damage by (-box->x, -box->y).
bool fx_render_pass_begin_animation_box(struct fx_gles_render_pass* pass, const struct wlr_box* box);
bool fx_render_pass_begin_isolation(struct fx_gles_render_pass* pass);
void fx_render_pass_cancel_isolation(struct fx_gles_render_pass* pass);
// Opens the pass's single group capture. box is in parent pixels; translate
// draws into the capture before end_capture.
bool fx_render_pass_begin_capture(struct fx_gles_render_pass* pass, const struct wlr_box* box);
void fx_render_pass_end_capture(
    struct fx_gles_render_pass* pass, const struct wlr_box* box, const pixman_region32_t* clip
);
// Releases a reusable shadow caster texture and returns its scratch buffer to the pool.
void fx_render_pass_release_shadow_caster(struct fx_gles_render_pass* pass, struct wlr_texture* caster);
// `box` and `logical_box` are the node's boxes; `expand` (logical px) grows the
// drawn rectangle on every side. `uv` in the program spans the drawn rectangle.
void fx_render_pass_end_animation(
    struct fx_gles_render_pass* pass, struct fx_effect_shader* shader, const struct fx_animation_parameters* parameters,
    const struct wlr_box* box, const struct wlr_box* logical_box, enum wl_output_transform transform,
    const pixman_region32_t* clip, int expand
);

// Consume the current capture as a shadow caster. Always restores the parent
// target, including on allocation failure. When `out_caster` is non-NULL and
// the shadow renders, ownership of the caster texture transfers to `*out_caster`
// instead of destroying it (release via fx_render_pass_release_shadow_caster).
// False requests the analytic fallback. `outline` is the window's rounded
// shape in parent buffer pixels before `outline_outset` grows it, as in
// fx_render_box_shadow_options.
bool fx_render_pass_end_animation_shadow(
    struct fx_gles_render_pass* pass, float softness, float offset_x, float offset_y, const float color[4],
    const struct clipped_fregion* outline, float outline_outset, const pixman_region32_t* clip,
    struct wlr_texture** out_caster
);

struct fx_gradient {
  float degree;
  /* The full area the gradient fit too, for borders use the window size */
  struct wlr_box range;
  /* The center of the gradient, {0.5, 0.5} for normal*/
  float origin[2];
  /* 1 = Linear, 2 = Conic */
  int linear;
  /* Whether or not to blend the colors */
  int blend;
  int count;
  float* colors;
};

struct fx_render_texture_options {
  struct wlr_render_texture_options base;
  const struct wlr_box* clip_box; // Used to clip csd. Ignored if NULL
  struct fx_corner_fradii corners;
  // Multiplies the draw by this texture's alpha, placed at region_mask_box in render-buffer pixels. Ignored if NULL
  struct wlr_texture* region_mask;
  struct wlr_fbox region_mask_box;
  enum wl_output_transform region_mask_transform;
  float discard_transparent; // discard pixels with alpha < this; 0.0 discards nothing
  struct clipped_fregion clipped_region;
  // Texels the draw may sample, in buffer coordinates. Duplicates edge texels
  // when source snapping or fractional filtering reaches outside an interior
  // crop. Empty selects the regular shader without a sampling clamp.
  struct wlr_fbox sample_box;
  // Optional primary luminances, used by transfer functions whose shape
  // depends on the display black and white levels (BT.1886).
  const struct wlr_color_luminances* luminances;
  // Compress HDR highlights into the SDR range before blending this content.
  // Intermediate textures leave this unset so a scene is not mapped twice.
  bool map_hdr_to_sdr;
  // Decode for a source curve with no named transfer function: an EOTF
  // exponent (0 = none) or a 3x1D LUT transform (NULL = none). base's
  // transfer_function still describes the luminances and is ignored for the
  // decode when one of these is set.
  float transfer_function_power;
  struct wlr_color_transform* decode_transform;
  // Unrounded destination in render-buffer pixels, for texture coordinates and
  // filter footprint. Empty uses base.dst_box for both sampling and rasterization.
  struct wlr_fbox sampling_box;
  // Unrounded clip rectangle in render-buffer pixels for continuous corner_alpha()
  // edges (both rounded and straight) matching wlr_scene_border's sampling_hole.
  struct wlr_fbox sampling_clip_box;
};

struct fx_render_rect_options {
  struct wlr_render_rect_options base;
  struct clipped_fregion clipped_region;
};

struct fx_render_rect_grad_options {
  struct wlr_render_rect_options base;
  struct fx_gradient gradient;
};

struct fx_render_rounded_rect_options {
  struct wlr_render_rect_options base;
  struct fx_corner_fradii corners;
  struct clipped_fregion clipped_region;
};

struct fx_render_border_options {
  struct wlr_box box;
  const pixman_region32_t* clip;
  struct clipped_fregion clipped_region;
  struct wlr_fbox sampling_hole;
  struct fx_corner_fradii seam_corners;
  struct fx_corner_fradii outer_corners;
  float inner_width;
  float outer_width;
  struct wlr_render_color inner_color;
  struct wlr_render_color outer_color;
};

struct fx_render_rounded_rect_grad_options {
  struct wlr_render_rect_options base;
  struct fx_gradient gradient;
  struct fx_corner_fradii corners;
};

struct fx_render_box_shadow_options {
  // Physical offset from the cutout to the shadow caster.
  float offset_x, offset_y;
  float clip_outset;
  struct wlr_box box;
  struct clipped_fregion clipped_region;
  /* Clip region, leave NULL to disable clipping */
  const pixman_region32_t* clip;

  float blur_sigma;
  int corner_radius;
  struct wlr_render_color color;
};

struct fx_effect_composite;

enum fx_live_blur_cache {
  FX_LIVE_BLUR_CACHE_NONE = 0,
  FX_LIVE_BLUR_CACHE_USE,
  FX_LIVE_BLUR_CACHE_STORE,
};

struct fx_render_blur_pass_options {
  const struct fx_shell_material* shell;
  float shell_scale;
  int shell_width, shell_height;
  enum wl_output_transform shell_transform;
  const struct fx_effect_composite* backdrop;
  struct fx_render_texture_options tex_options;
  const struct fx_render_texture_options* mask_textures;
  size_t mask_texture_count;
  struct wlr_box unmasked_box;
  // Pixels the mask is known to pass, in output buffer coordinates. The composite draws them without the stencil
  // test; the stencil is cleared and the mask drawn only over the rest of the blur. NULL when no pixel is known.
  const pixman_region32_t* mask_pass_region;
  struct fx_framebuffer* current_buffer;
  struct blur_data* blur_data;
  bool use_optimized_blur;
  float ignore_alpha; // 0.0 = blur whole box; >0 = skip pixels with mask alpha < value
  float blur_strength;
  struct fx_corner_fradii corners;
  struct clipped_fregion clipped_region;
  // Live blur reuse, set by the scene for live blur nodes it tracks: USE composites the level kept for
  // the node instead of blurring again, STORE blurs as usual and keeps `live_cache_store` (level texels) of
  // the half-resolution level. A STORE sets *live_cache_stored once the texels are kept.
  enum fx_live_blur_cache live_cache;
  const pixman_region32_t* live_cache_store;
  bool* live_cache_stored;
};

struct fx_gles_render_pass* fx_get_render_pass(struct wlr_render_pass* render_pass);

/**
 * Attaches the output's offscreen buffer set to the render pass. The
 * individual buffers are allocated when an effect first needs them.
 */
bool fx_render_pass_init_offscreen_buffers(struct wlr_render_pass* render_pass, struct wlr_output* output);

/**
 * Returns the buffer holding the pixels saved around blurred regions,
 * allocating it on first use. NULL without offscreen buffers or when the
 * allocation failed.
 */
struct fx_framebuffer* fx_render_pass_blur_saved_pixels_buffer(struct fx_gles_render_pass* pass);

/**
 * Whether the live blur level kept in `fbos` was stored at `generation` and still fits this pass: same
 * half-resolution size and format as the blur levels the pass would compute now.
 */
bool fx_render_pass_live_blur_level_ready(
    const struct fx_gles_render_pass* pass, const struct fx_offscreen_buffers* fbos, uint64_t generation
);

/**
 * Render a fx texture.
 */
void fx_render_pass_add_texture(
    struct fx_gles_render_pass* render_pass, const struct fx_render_texture_options* options
);

/**
 * Render a rectangle.
 */
void fx_render_pass_add_rect(struct fx_gles_render_pass* render_pass, const struct fx_render_rect_options* options);

/**
 * Render a rectangle with a gradient.
 */
void fx_render_pass_add_rect_grad(
    struct fx_gles_render_pass* render_pass, const struct fx_render_rect_grad_options* options
);

/**
 * Render a rounded rectangle.
 */
void fx_render_pass_add_rounded_rect(
    struct fx_gles_render_pass* render_pass, const struct fx_render_rounded_rect_options* options
);

/**
 * Render a two-color rounded border.
 */
void fx_render_pass_add_border(struct fx_gles_render_pass* render_pass, const struct fx_render_border_options* options);

/**
 * Render a rounded rectangle with a gradient.
 */
void fx_render_pass_add_rounded_rect_grad(
    struct fx_gles_render_pass* render_pass, const struct fx_render_rounded_rect_grad_options* options
);

/**
 * Render a box shadow.
 */
void fx_render_pass_add_box_shadow(
    struct fx_gles_render_pass* pass, const struct fx_render_box_shadow_options* options
);

/**
 * Render blur.
 */
void fx_render_pass_add_blur(struct fx_gles_render_pass* pass, struct fx_render_blur_pass_options* fx_options);

/**
 * Render optimized blur. False when the blur or its copies fail, which leaves
 * the cache stale.
 */
bool fx_render_pass_add_optimized_blur(
    struct fx_gles_render_pass* pass, struct fx_render_blur_pass_options* fx_options
);

/**
 * Whether `fbos` holds an optimized blur cache usable by the current pass
 * without falling back to live blur.
 */
bool fx_render_pass_has_usable_optimized_blur(
    const struct fx_gles_render_pass* pass, const struct fx_offscreen_buffers* fbos
);

/**
 * Render from one buffer to another. False when the source cannot be sampled.
 */
bool fx_render_pass_read_to_buffer(
    struct fx_gles_render_pass* pass, pixman_region32_t* region, struct fx_framebuffer* dst_buffer,
    struct fx_framebuffer* src_buffer
);

#endif
