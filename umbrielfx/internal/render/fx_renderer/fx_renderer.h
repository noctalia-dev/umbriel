#ifndef _FX_OPENGL_H
#define _FX_OPENGL_H

#include "render/fx_renderer/shaders.h"
#include "render/tracy.h"

#include <GLES2/gl2.h>
#include <stdbool.h>
#include <time.h>
#include <umbrielfx/render/fx_renderer/fx_renderer.h>
#include <wlr/render/egl.h>
#include <wlr/render/interface.h>
#include <wlr/render/swapchain.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/util/addon.h>
#include <wlr/util/box.h>

struct fx_framebuffer;
struct wlr_allocator;

void fx_renderer_set_allocator(struct wlr_renderer* renderer, struct wlr_allocator* allocator);
bool fx_output_set_sdr_transfer_function(struct wlr_output* output, enum wlr_color_transfer_function transfer_function);
enum wlr_color_transfer_function fx_output_get_sdr_transfer_function(struct wlr_output* output);

// Whether rendering this output buffer directly matches the precision and
// clamping of the shared SDR target, which is 8-bit or FP16. Other formats,
// such as 10-bit with or without FP16 support, would differ between direct and
// offscreen frames, so they keep composing offscreen.
bool fx_renderer_sdr_direct_matches_composition(struct wlr_buffer* buffer);

// Whether the saved optimized blur is valid, encoded SDR and matches this
// output buffer's size and effect format.
bool fx_renderer_optimized_blur_ready(struct wlr_output* output, struct wlr_buffer* buffer, bool needs_no_blur);

struct fx_renderer_stats {
  uint64_t alloc_count;
  uint64_t live_scratch_bytes;
  uint64_t live_cache_bytes;
};

void fx_renderer_reset_stats_for_test(struct wlr_renderer* renderer);
struct fx_renderer_stats fx_renderer_get_stats_for_test(struct wlr_renderer* renderer);
uint64_t fx_framebuffer_bytes(const struct fx_framebuffer* fb);

struct fx_pixel_format {
  uint32_t drm_format;
  // optional field, if empty then internalformat = format
  GLint gl_internalformat;
  GLint gl_format, gl_type;
};

bool is_fx_pixel_format_supported(const struct fx_renderer* renderer, const struct fx_pixel_format* format);
const struct fx_pixel_format* get_fx_format_from_drm(uint32_t fmt);
const struct fx_pixel_format* get_fx_format_from_gl(GLint gl_format, GLint gl_type, bool alpha);
void get_fx_shm_formats(const struct fx_renderer* renderer, struct wlr_drm_format_set* out);
GLenum fx_resolve_gl_type(const struct fx_renderer* renderer, GLenum gl_type);
GLint fx_resolve_internal_format(const struct fx_renderer* renderer, const struct fx_pixel_format* fmt);

GLuint fx_framebuffer_get_fbo(struct fx_framebuffer* buffer);

// Creates or refreshes the sampling view in the current context. Keeps the
// active texture unit and unbinds the target after importing its EGLImage.
GLuint fx_framebuffer_get_texture(struct fx_framebuffer* buffer);

/**
 * Copies a readback framebuffer's renderbuffer into its DMA-BUF. Returns false
 * when the DMA-BUF cannot be mapped or the read fails.
 */
bool fx_framebuffer_write_back(struct fx_framebuffer* buffer);

/**
 * Attaches a stencil renderbuffer to the framebuffer on first use. Leaves the
 * framebuffer bound. Returns false when no stencil could be attached.
 */
bool fx_framebuffer_ensure_stencil(struct fx_framebuffer* buffer);

///
/// fx_framebuffer
///

struct fx_framebuffer {
  struct wlr_buffer* buffer;
  struct fx_renderer* renderer;
  struct wl_list link; // fx_renderer.buffers
  bool external_only;
  // Rendered into GL renderbuffer storage and copied into the DMA-BUF on submit,
  // for layouts EGL can sample but not render (see fx_renderer.readback_formats).
  bool readback;
  bool owned;
  uint32_t drm_format;
  // Non-NULL when this is a swapchain target using output-local scratch buffers
  struct fx_offscreen_buffers* output_buffers;
  uint64_t output_generation;
  struct fx_framebuffer* blend_buffer;
  struct fx_framebuffer* blend_parent;
  struct fx_framebuffer* sdr_capture_buffer;
  struct fx_framebuffer* sdr_capture_parent;
  bool capture_sdr;
  bool sdr_capture_valid;
  // Encoding of the SDR capture: the sdr_tf of the pass that rendered this buffer
  enum wlr_color_transfer_function sdr_capture_tf;
  // Unfiltered composition of this swapchain buffer while a capture is pending
  // with effects excluded from captures. dmabuf imports read it instead.
  struct fx_framebuffer* effect_capture_buffer;
  struct fx_framebuffer* effect_capture_parent;
  bool effect_capture_valid;
  const void* effect_capture_owner;
  const void* capture_policy_owner;
  bool capture_protected;

  EGLImageKHR image;
  GLuint rbo;
  GLuint fbo;
  GLuint tex;
  GLuint sb; // Stencil

  struct wlr_addon addon;
};

/**
 * Should only be used with custom fbs.
 * Note: Does not bind back to the default Framebuffer!
 */
void fx_framebuffer_get_or_create_custom(
    struct fx_renderer* fx_renderer, struct wlr_allocator* allocator, int width, int height, uint32_t format,
    struct fx_framebuffer** fx_buffer, bool* failed
);

struct fx_framebuffer* fx_framebuffer_get_or_create(struct fx_renderer* renderer, struct wlr_buffer* wlr_buffer);

void fx_framebuffer_bind(struct fx_framebuffer* buffer);

/**
 * Destroy the fx_framebuffer.
 * Note: Doesn't drop the wlr_buffer, so should only be used internally.
 */
void fx_framebuffer_destroy(struct fx_framebuffer* buffer);

// Drops the buffer's effect capture and clears its owner.
void fx_framebuffer_release_effect_capture(struct fx_framebuffer* buffer);

// Draws all of `source` over `target` in a pass of its own, decoding `source`
// with `transfer_function` and encoding `target` with `target_tf`. Leaves no
// framebuffer bound. The pass takes `target_tf` as its sdr_tf, so an unset
// `transfer_function` copies without conversion. Explicit transfer functions
// retain their declared meaning.
bool fx_framebuffer_copy(
    struct fx_framebuffer* target, struct fx_framebuffer* source, enum wlr_color_transfer_function transfer_function,
    enum wlr_color_transfer_function target_tf
);

///
/// fx_texture
///

struct fx_texture {
  // Format discovery is allowed; pixel reads and copies are refused.
  bool capture_blocked;
  struct wlr_texture wlr_texture;
  struct fx_renderer* fx_renderer;
  struct wl_list link; // fx_renderer.textures

  GLuint target;

  // If this texture is imported from a buffer, the texture is does not own
  // these states. These cannot be destroyed along with the texture in this
  // case.
  GLuint tex;
  GLuint fbo;

  bool has_alpha;

  uint32_t drm_format;           // for mutable textures only, used to interpret upload data
  struct fx_framebuffer* buffer; // for DMA-BUF imports only
  struct wlr_buffer* locked_buffer;
};

struct fx_texture* fx_get_texture(struct wlr_texture* wlr_texture);

void fx_texture_destroy(struct fx_texture* texture);

bool wlr_texture_is_fx(struct wlr_texture* wlr_texture);

bool wlr_renderer_is_fx(struct wlr_renderer* wlr_renderer);

struct fx_render_timer* fx_get_render_timer(struct wlr_render_timer* timer);

struct fx_texture* fx_get_texture(struct wlr_texture* wlr_texture);

struct wlr_renderer* fx_renderer_create_egl(struct wlr_egl* egl);

struct wlr_egl* wlr_fx_renderer_get_egl(struct wlr_renderer* renderer);

void push_fx_debug_(struct fx_renderer* renderer, const char* file, const char* func);

#define push_fx_debug(renderer) push_fx_debug_(renderer, _WLR_FILENAME, __func__)

void pop_fx_debug(struct fx_renderer* renderer);

///
/// Render Timer
///

struct fx_render_timer {
  struct wlr_render_timer base;
  struct fx_renderer* renderer;
  struct timespec cpu_start;
  struct timespec cpu_end;
  GLuint id;
  GLint64 gl_cpu_end;
};

bool wlr_render_timer_is_fx(struct wlr_render_timer* timer);

///
/// fx_renderer
///

/**
 * OpenGL ES 2 renderer.
 *
 * Care must be taken to avoid stepping each other's toes with EGL contexts:
 * the current EGL is global state. The GLES2 renderer operations will save
 * and restore any previous EGL context when called. A render pass is seen as
 * a single operation.
 *
 * The GLES2 renderer doesn't support arbitrarily nested render passes. It
 * supports a subset only: after a nested render pass is created, any parent
 * render pass can't be used before the nested render pass is submitted.
 */

struct fx_renderer {
  struct wlr_renderer wlr_renderer;

  struct wlr_egl* egl;
  int drm_fd;
  struct wlr_allocator* allocator;

  struct wlr_drm_format_set shm_texture_formats;
  // EGL render formats plus readback_formats
  struct wlr_drm_format_set render_formats;
  // DMA-BUF layouts a pass renders through a readback framebuffer
  struct wlr_drm_format_set readback_formats;

  bool is_gles3;
  bool nvidia_sync_workaround;
  enum fx_corner_shape corner_shape;

  const char* exts_str;
  struct {
    bool EXT_read_format_bgra;
    bool OES_rgb8_rgba8;
    bool KHR_debug;
    bool OES_egl_image_external;
    bool OES_egl_image;
    bool EXT_texture_type_2_10_10_10_REV;
    bool OES_texture_half_float_linear;
    bool half_float_linear;
    bool EXT_texture_norm16;
    bool EXT_disjoint_timer_query;
  } exts;

  struct {
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC glEGLImageTargetTexture2DOES;
    PFNGLDEBUGMESSAGECALLBACKKHRPROC glDebugMessageCallbackKHR;
    PFNGLDEBUGMESSAGECONTROLKHRPROC glDebugMessageControlKHR;
    PFNGLPOPDEBUGGROUPKHRPROC glPopDebugGroupKHR;
    PFNGLPUSHDEBUGGROUPKHRPROC glPushDebugGroupKHR;
    PFNGLEGLIMAGETARGETRENDERBUFFERSTORAGEOESPROC glEGLImageTargetRenderbufferStorageOES;
    PFNGLGETGRAPHICSRESETSTATUSKHRPROC glGetGraphicsResetStatusKHR;
    PFNGLGENQUERIESEXTPROC glGenQueriesEXT;
    PFNGLDELETEQUERIESEXTPROC glDeleteQueriesEXT;
    PFNGLQUERYCOUNTEREXTPROC glQueryCounterEXT;
    PFNGLGETQUERYOBJECTUIVEXTPROC glGetQueryObjectuivEXT;
    PFNGLGETQUERYOBJECTUI64VEXTPROC glGetQueryObjectui64vEXT;
    PFNGLGETINTEGER64VEXTPROC glGetInteger64vEXT;
    TRACY_FN(PFNGLGETQUERYIVEXTPROC glGetQueryivEXT;)
  } procs;

  struct {
    struct quad_shader quad;
    struct quad_shader quad_clip;
    struct quad_grad_shader quad_grad;
    struct quad_round_shader quad_round;
    struct border_shader border;
    struct quad_grad_round_shader quad_grad_round;

    struct tex_shader tex_rgba;
    struct tex_shader tex_rgbx;
    struct tex_shader tex_ext;
    struct tex_shader tex_effects_rgba;
    struct tex_shader tex_effects_rgbx;
    struct tex_shader tex_effects_ext;
    struct tex_shader tex_clamp_rgba;
    struct tex_shader tex_clamp_rgbx;
    struct tex_shader tex_clamp_ext;
    struct tex_shader tex_clamp_effects_rgba;
    struct tex_shader tex_clamp_effects_rgbx;
    struct tex_shader tex_clamp_effects_ext;
    struct tex_shader tex_box_rgba;
    struct tex_shader tex_box_rgbx;
    struct tex_shader tex_box_ext;
    struct tex_shader tex_box_effects_rgba;
    struct tex_shader tex_box_effects_rgbx;
    struct tex_shader tex_box_effects_ext;
    struct tex_shader tex_box_clamp_rgba;
    struct tex_shader tex_box_clamp_rgbx;
    struct tex_shader tex_box_clamp_ext;
    struct tex_shader tex_box_clamp_effects_rgba;
    struct tex_shader tex_box_clamp_effects_rgbx;
    struct tex_shader tex_box_clamp_effects_ext;
    struct output_shader output;

    struct box_shadow_shader box_shadow;
    struct blur_shader blur1;
    struct blur_shader blur2;
    struct blur2_with_effects_shader blur2_with_effects;
    struct blur2_composite_shader blur2_composite;
    struct blur2_composite_shader blur2_composite_corners;
    struct blur2_composite_shader blur2_with_effects_composite;
    struct blur2_composite_shader blur2_with_effects_composite_corners;
    struct shell_composite_shader shell_blur, shell_fill;
  } shaders;

  bool animation_shadow_attempted;
  // Each effect copy failure is logged once per renderer.
  bool in_place_copy_failure_logged;
  bool effect_capture_failure_logged;
  // A content decode transform this renderer cannot apply is logged once.
  bool content_decode_fallback_logged;
  // Set only through the matching fx_renderer_fail_*_for_test functions.
  bool fail_target_copies_for_test;
  bool fail_effect_capture_for_test;
  bool fail_animation_capture_for_test;
  // Set only through fx_renderer_split_blur_composite_for_test.
  bool split_blur_composite_for_test;
  struct fx_renderer_stats stats;
  struct fx_effect_shader* animation_shadow_horizontal;
  struct fx_effect_shader* animation_shadow_vertical;

  // Linked on first use; a failed link is not retried.
  bool effect_light_attempted;
  GLuint effect_light_program;
  GLint effect_light_proj, effect_light_tex_proj, effect_light_pos, effect_light_tex, effect_light_gain,
      effect_light_linear, effect_light_emission, effect_light_source_linear, effect_light_threshold,
      effect_light_source_region;

  struct wl_list buffers;           // fx_framebuffer.link
  struct wl_list textures;          // fx_texture.link
  struct wl_list offscreen_buffers; // fx_offscreen_buffers.link
  struct wl_list lut_textures;      // fx_lut_texture.link

  TRACY_FN(struct tracy_data* tracy_data;)
};

struct fx_lut_texture {
  struct wlr_addon addon;
  struct wl_list link; // fx_renderer.lut_textures
  struct fx_renderer* renderer;
  GLuint texture;
  float dim;
};

void fx_lut_texture_destroy(struct fx_lut_texture* lut);

#endif
