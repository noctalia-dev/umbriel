#ifndef FX_EFFECT_PRIVATE_H
#define FX_EFFECT_PRIVATE_H

#include <GLES2/gl2.h>
#include <pixman.h>
#include <stdbool.h>
#include <stddef.h>
#include <umbrielfx/render/effect.h>
#include <wayland-server-core.h>
#include <wayland-server-protocol.h>
#include <wlr/util/box.h>

struct fx_animation_history;
struct fx_gles_render_pass;
struct fx_renderer;
struct wlr_output;

#define FX_EFFECT_UNIFORM_CACHE 48

struct fx_effect_uniform {
  char name[FX_UNIFORM_NAME_MAX];
  GLint location;
  GLenum type;
  GLint size;
  bool warned;
};

struct fx_effect_shader {
  struct fx_renderer* renderer;
  unsigned references;
  struct wl_listener destroy;
  enum fx_effect_kind kind;
  char label[128]; // for diagnostics; truncated
  GLuint program;
  GLint proj, tex_proj, position, tex, sample_matrix;
  GLint previous_tex, previous_sample_matrix;
  GLint incoming_tex, audio_tex;
  GLint progress, linear_progress, direction, random_seed;
  GLint size, scale, expand;
  bool shape_preserving;
  bool bounded;
  unsigned uniform_count;
  struct fx_effect_uniform uniforms[FX_EFFECT_UNIFORM_CACHE];
};

const struct fx_effect_uniform* fx_effect_shader_uniform(const struct fx_effect_shader* shader, const char* name);
// The program must be in use. A name the program lacks is ignored; a type
// mismatch or a count past the entry's storage is ignored. A count above the
// program's active array size binds the active elements. Each case is logged
// once per program and name.
void fx_effect_shader_bind_uniform(struct fx_effect_shader* shader, const struct fx_uniform* uniform);
// Same validation, cached lookup and active-array clamping for dedicated draw
// inputs larger than fx_uniform's inline storage. data_bytes bounds the input.
void fx_effect_shader_bind_uniform_data(
    struct fx_effect_shader* shader, const char* name, enum fx_uniform_type type, unsigned element_count,
    const void* data, size_t data_bytes
);
void fx_effect_shader_bind_parameters(
    struct fx_effect_shader* shader, const struct fx_animation_parameters* parameters
);
bool fx_effect_shader_uses_history(const struct fx_effect_shader* shader);
// Whether the program's result depends only on its capture, geometry and parameters: it reads
// neither its previous result nor the audio spectrum, so an unchanged input reproduces it.
bool fx_effect_shader_cacheable(const struct fx_effect_shader* shader);

// Border geometry in buffer pixels relative to the composite box, in unrotated texture axes.
struct fx_effect_geometry {
  struct wlr_box hole;
  float radius[4]; // tl, tr, br, bl buffer px
};

// Everything a persistent composite's result depends on besides the pass's
// format and color handling. `serial` advances with any change to the node,
// its subtree, its ancestors, or its slots' parameters.
struct fx_effect_cache_key {
  uint64_t serial;
  const struct fx_effect_shader* shader;
  struct wlr_box box;         // node box, buffer px
  struct wlr_box logical_box; // node box, logical
  float scale;                // output scale
  enum wl_output_transform transform;
  int expand;
  bool has_geometry;
  struct fx_effect_geometry geometry;
  // A shadow caster's key also holds a hash of what of its source is
  // visible, and the blur softness in buffer px; both zero otherwise.
  uint64_t visible;
  float softness;
};

#define FX_LIGHT_LEVELS 6

// A border slot's emission and its blur pyramid, rebuilt each time the slot composites.
struct fx_effect_light_cache {
  struct fx_renderer* renderer;
  struct wl_listener renderer_destroy;
  GLuint emission_texture, emission_framebuffer;
  int emission_width, emission_height;
  GLuint textures[FX_LIGHT_LEVELS + 1], framebuffers[FX_LIGHT_LEVELS + 1];
  int widths[FX_LIGHT_LEVELS + 1], heights[FX_LIGHT_LEVELS + 1], levels;
  int margin; // buffer px around the emission
  bool valid, failed;
};

struct fx_effect_light_cache* fx_effect_light_cache_create(struct fx_renderer* renderer);
void fx_effect_light_cache_destroy(struct fx_effect_light_cache* cache);
// Screen-blends the blurred emission over `box` (the proxy's buffer box), clipped.
void fx_render_pass_add_effect_light(
    struct fx_gles_render_pass* pass, struct fx_effect_light_cache* cache, const struct fx_effect_light* light,
    const struct wlr_box* box, const pixman_region32_t* clip
);

// Long cursor paths are dedicated draw inputs, not generic per-node uniforms.
struct fx_cursor_path {
  unsigned count;
  float points[64][4]; // uv, age seconds, stable birth phase
};

struct fx_effect_composite {
  struct fx_effect_shader* shader;
  const struct fx_animation_parameters* parameters;
  struct wlr_box box;         // node box, buffer px
  struct wlr_box logical_box; // node box, logical
  float scale;                // output scale
  enum wl_output_transform transform;
  int expand;
  const pixman_region32_t* capture_clip;
  const pixman_region32_t* output_clip;
  struct fx_animation_history* history;
  struct wlr_output* output;
  bool update_history;
  const struct fx_effect_geometry* geometry; // NULL unless a border slot composites a border node
  struct fx_effect_light_cache* light;       // NULL unless this composite emits light
  bool replace;                              // write without blending; set by the in-place path
  unsigned role;                             // selects the history: 0 display, 1 unfiltered capture
  const float* corner_radius;                // tl, tr, br, bl logical px for umbriel_corner_radius; may be NULL
  const float* pointer;                      // umbriel_pointer, uv in the drawn box; NULL unless a cursor kind
  const struct fx_cursor_path* pointer_path;
  const float* audio; // bands followed by availability; NULL supplies zero
  // The inputs of a result that may be kept in the history entry, so a later
  // frame with the same inputs draws it without the capture and program. NULL
  // for programs that read their previous result. The result is kept only
  // when the entry's last composite had the same key, so inputs that change
  // every frame never pay for the copy, and only when `cache_complete`.
  const struct fx_effect_cache_key* cache;
  // The capture clip covers every pixel of the box a later frame may draw.
  bool cache_complete;
};

// Whether the history entry of `output`, `renderer` and `role` holds a result
// committed for `key`. With a pass, the result must also match its format and
// color handling. `light` is the cache the composite would emit into; it must
// still hold that result's emission.
bool fx_effect_cache_matches(
    struct fx_animation_history* history, struct wlr_output* output, struct fx_renderer* renderer, unsigned role,
    const struct fx_effect_cache_key* key, const struct fx_effect_light_cache* light,
    const struct fx_gles_render_pass* pass
);
// Draws the cached result for `composite->cache` over the drawn box, clipped
// to `composite->output_clip`. False, drawing nothing, when no result matches
// or drawing fails; a failed draw also drops the result.
bool fx_render_pass_draw_effect_cache(struct fx_gles_render_pass* pass, const struct fx_effect_composite* composite);

// A shadow caster kept between frames, with its horizontal blur, in the
// history entry of `output` and `role`. `key->box` is the caster box.
struct fx_shadow_cache {
  struct fx_animation_history* history;
  struct wlr_output* output;
  unsigned role;
  const struct fx_effect_cache_key* key;
};
// Opens the shadow caster capture over `box`, like
// fx_render_pass_begin_animation_box. With `cache`, a caster whose key
// repeats the last one renders into the history entry, which keeps it with
// its blur once fx_render_pass_end_animation_shadow drew the shadow from
// nothing that fell back and the pass submits.
bool fx_render_pass_begin_animation_shadow(
    struct fx_gles_render_pass* pass, const struct wlr_box* box, const struct fx_shadow_cache* cache
);
// Draws the shadow from the caster kept for `cache->key`: only the vertical
// pass, clipped to `clip`. False, drawing nothing, when no caster matches
// the key and the pass's format and color handling, or drawing fails; a
// failed draw also drops the kept caster.
bool fx_render_pass_draw_shadow_cache(
    struct fx_gles_render_pass* pass, const struct fx_shadow_cache* cache, float softness, float offset_x,
    float offset_y, const float color[4], const pixman_region32_t* clip
);
// The box a composite over `box` draws in: `box` grown by `expand` in buffer
// pixels, rounded up.
struct wlr_box fx_effect_composite_drawn_box(const struct wlr_box* box, const struct wlr_box* logical_box, int expand);
// Pops the capture begun by fx_render_pass_begin_animation and draws it
// through the composite's program.
void fx_render_pass_end_effect(struct fx_gles_render_pass* pass, const struct fx_effect_composite* composite);
// Pop two full-output captures and replace the parent with their transition.
void fx_render_pass_end_workspace(struct fx_gles_render_pass* pass, const struct fx_effect_composite* composite);
// Renders `composite->shader` over the current target's pixels under `box`,
// writing back with blending off through the rounded mask. The subtree must
// already be drawn. Reads and promotes history like a capture composite.
// `expand` is ignored: the mask rounds the node box.
void fx_render_pass_effect_in_place(struct fx_gles_render_pass* pass, const struct fx_effect_composite* composite);
// Copies the target, encoded as a dmabuf import of the output buffer reads it,
// into the output buffer's effect capture. Imports read the copy once the pass
// submits. The target stays bound.
bool fx_render_pass_save_effect_capture(struct fx_gles_render_pass* pass);

#endif
