#ifndef _FX_SHADERS_H
#define _FX_SHADERS_H

#include "types/fx/clipped_region.h"

#include <GLES2/gl2.h>
#include <stdbool.h>
#include <umbrielfx/types/fx/clipped_region.h>
#include <wayland-server-core.h>

struct fx_renderer;

#include "render/fx_renderer/effect.h"

GLuint compile_shader(GLuint type, const GLchar* src);

GLuint link_program(const GLchar* frag_src);

bool check_gl_ext(const char* exts, const char* ext);

void load_gl_proc(void* proc_ptr, const char* name);

enum fx_tex_shader_source {
  SHADER_SOURCE_TEXTURE_RGBA = 1,
  SHADER_SOURCE_TEXTURE_RGBX = 2,
  SHADER_SOURCE_TEXTURE_EXTERNAL = 3,
};

struct shader_corner_radii {
  GLint top_left;
  GLint top_right;
  GLint bottom_left;
  GLint bottom_right;
};

void uniform_corner_radii_set(const struct shader_corner_radii* uniform, const struct fx_corner_fradii* corners);

struct quad_shader {
  GLuint program;
  GLint proj;
  GLint color;
  GLint pos_attrib;

  // Only used for the effects shader
  struct {
    GLint clip_size;
    GLint clip_position;
    GLint clip_inside;
    struct shader_corner_radii clip_radius;
    GLint corner_shape;
  } effects;
};

bool link_quad_program(struct quad_shader* shader, bool clip);

struct quad_grad_shader {
  int max_len;

  GLuint program;
  GLint proj;
  GLint colors;
  GLint size;
  GLint degree;
  GLint grad_box;
  GLint pos_attrib;
  GLint linear;
  GLint origin;
  GLint count;
  GLint blend;
};

bool link_quad_grad_program(struct quad_grad_shader* shader, int max_len);

struct quad_round_shader {
  GLuint program;
  GLint proj;
  GLint color;
  GLint pos_attrib;
  GLint size;
  GLint position;

  struct shader_corner_radii radius;

  GLint clip_size;
  GLint clip_position;
  GLint clip_inside;
  struct shader_corner_radii clip_radius;

  GLint border_width;
  GLint border_inner_width;
  GLint border_inner_color;
  GLint corner_shape;
};

bool link_quad_round_program(struct quad_round_shader* shader);

struct border_shader {
  GLuint program;
  GLint proj;
  GLint color;
  GLint pos_attrib;
  GLint clip_size;
  GLint clip_position;
  struct shader_corner_radii inner_radius;
  struct shader_corner_radii seam_radius;
  struct shader_corner_radii outer_radius;
  GLint inner_width;
  GLint outer_width;
  GLint inner_color;
  GLint corner_shape;
};

bool link_border_program(struct border_shader* shader);

struct quad_grad_round_shader {
  GLuint program;
  GLint proj;
  GLint color;
  GLint pos_attrib;
  GLint size;
  GLint position;

  GLint colors;
  GLint grad_size;
  GLint degree;
  GLint grad_box;
  GLint linear;
  GLint origin;
  GLint count;
  GLint blend;

  struct shader_corner_radii radius;
  GLint corner_shape;

  int max_len;
};

bool link_quad_grad_round_program(struct quad_grad_round_shader* shader, int max_len);

struct tex_shader {
  GLuint program;
  GLint proj;
  GLint tex_proj;
  GLint tex;
  GLint alpha;
  GLint source_tf;
  GLint source_tf_power;
  GLint primaries_matrix;
  GLint lum_multiplier;
  GLint source_luminances;
  GLint target_tf;
  GLint map_hdr_to_sdr;
  GLint source_lut;
  GLint source_lut_dim;
  GLint pos_attrib;

  GLint discard_transparent;
  GLint sample_bounds;

  // Only used for the downsample (box) variants
  GLint box_ratio;
  GLint box_texture_size;
  GLint taps;
  GLint tap_step;
  GLint box_tf;

  // Only used for the effects shader
  struct {
    GLint size;
    GLint position;
    struct shader_corner_radii radius;

    GLint clip_size;
    GLint clip_position;
    GLint clip_inside;
    struct shader_corner_radii clip_radius;
    GLint corner_shape;
  } effects;
};

bool link_tex_program(
    struct tex_shader* shader, enum fx_tex_shader_source source, bool effects, bool sample_clamp, bool downsample
);

struct output_shader {
  GLuint program;
  GLint proj;
  GLint tex_proj;
  GLint tex;
  GLint copy_encoded_sdr;
  GLint matrix;
  GLint inverse_eotf;
  GLint lut;
  GLint lut_dim;
  GLint has_lut;
  GLint icc_lut;
  GLint icc_lut_dim;
  GLint pos_attrib;
};

bool link_output_program(struct output_shader* shader);

struct box_shadow_shader {
  GLuint program;
  GLint proj;
  GLint color;
  GLint pos_attrib;
  GLint position;
  GLint size;
  GLint blur_sigma;
  GLint corner_radius;

  GLint clip_position;
  GLint clip_inside;
  GLint clip_size;
  struct shader_corner_radii clip_radius;
  GLint corner_shape;
};

bool link_box_shadow_program(struct box_shadow_shader* shader);

struct blur_shader {
  GLuint program;
  GLint proj;
  GLint tex_proj;
  GLint tex;
  GLint pos_attrib;
  GLint radius;
  GLint halfpixel;
  GLint sample_bounds;
};

bool link_blur1_program(struct blur_shader* shader);
bool link_blur2_program(struct blur_shader* shader);

struct blur2_with_effects_shader {
  struct blur_shader base;
  GLint linear;
  GLint noise;
  GLint brightness;
  GLint contrast;
  GLint saturation;
};

bool link_blur2_with_effects_program(struct blur2_with_effects_shader* shader);

// The final blur upsample drawn straight into the pass target. The effects
// uniforms are -1 without blur effects, the corner ones without corners.
struct blur2_composite_shader {
  struct blur2_with_effects_shader blur;
  GLint alpha;
  GLint clamp_level;

  struct {
    GLint size;
    GLint position;
    struct shader_corner_radii radius;

    GLint clip_size;
    GLint clip_position;
    GLint clip_inside;
    struct shader_corner_radii clip_radius;
    GLint corner_shape;
  } corners;
};

bool link_blur2_composite_program(struct blur2_composite_shader* shader, bool effects, bool corners);
struct shell_composite_shader {
  struct blur2_composite_shader composite;
  GLint local, extent, bar, radii, card, style, shadow, shadow_color, corner_shape, tint, outline;
  GLint shell_mask, mask_box;
};

bool link_shell_composite_program(struct shell_composite_shader* shader, bool blur);

#endif
