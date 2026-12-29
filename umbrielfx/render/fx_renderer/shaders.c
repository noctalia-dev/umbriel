#include "render/fx_renderer/shaders.h"

#include "render/egl.h"
#include "render/fx_renderer/corner_shape.h"
#include "render/fx_renderer/fx_renderer.h"

#include <EGL/egl.h>
#include <stdio.h>
#include <stdlib.h>
#include <umbrielfx/types/fx/clipped_region.h>
#include <wlr/util/log.h>

// shaders
#include "GLES2/gl2.h"
#include "blur1_frag_src.h"
#include "blur2_frag_src.h"
#include "border_frag_src.h"
#include "box_shadow_frag_src.h"
#include "box_shadow_glsl_src.h"
#include "common_vert_src.h"
#include "corner_alpha_frag_src.h"
#include "corner_shape_glsl_src.h"
#include "gradient_frag_src.h"
#include "icc_lut_frag_src.h"
#include "output_frag_src.h"
#include "quad_frag_src.h"
#include "quad_grad_frag_src.h"
#include "quad_grad_round_frag_src.h"
#include "quad_round_frag_src.h"
#include "tex_frag_src.h"

// corner_alpha.frag runs on the shared corner code, with the smooth extent defined from C.
static char
    corner_src[sizeof(FX_CORNER_SHAPE_GLSL_DEFINE) + sizeof(corner_shape_glsl_src) + sizeof(corner_alpha_frag_src)];

static const char* corner_alpha_src(void) {
  if (corner_src[0] == '\0') {
    snprintf(
        corner_src, sizeof(corner_src), "%s%s%s", FX_CORNER_SHAPE_GLSL_DEFINE, corner_shape_glsl_src,
        corner_alpha_frag_src
    );
  }
  return corner_src;
}

GLuint compile_shader(GLuint type, const GLchar* src) {
  GLuint shader = glCreateShader(type);
  glShaderSource(shader, 1, &src, NULL);
  glCompileShader(shader);

  GLint ok;
  glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
  if (ok == GL_FALSE) {
    char log[4096];
    glGetShaderInfoLog(shader, sizeof(log), NULL, log);
    wlr_log(WLR_ERROR, "Failed to compile shader: %s", log);
    glDeleteShader(shader);
    shader = 0;
  }

  return shader;
}

GLuint link_program(const GLchar* frag_src) {
  GLuint vert = compile_shader(GL_VERTEX_SHADER, common_vert_src);
  if (!vert) {
    goto error;
  }

  GLuint frag = compile_shader(GL_FRAGMENT_SHADER, frag_src);
  if (!frag) {
    glDeleteShader(vert);
    goto error;
  }

  GLuint prog = glCreateProgram();
  glAttachShader(prog, vert);
  glAttachShader(prog, frag);
  glLinkProgram(prog);

  glDetachShader(prog, vert);
  glDetachShader(prog, frag);
  glDeleteShader(vert);
  glDeleteShader(frag);

  GLint ok;
  glGetProgramiv(prog, GL_LINK_STATUS, &ok);
  if (ok == GL_FALSE) {
    char log[4096];
    glGetProgramInfoLog(prog, sizeof(log), NULL, log);
    wlr_log(WLR_ERROR, "Failed to link shader: %s", log);
    glDeleteProgram(prog);
    goto error;
  }

  return prog;

error:
  return 0;
}

bool check_gl_ext(const char* exts, const char* ext) {
  size_t extlen = strlen(ext);
  const char* end = exts + strlen(exts);

  while (exts < end) {
    if (exts[0] == ' ') {
      exts++;
      continue;
    }
    size_t n = strcspn(exts, " ");
    if (n == extlen && strncmp(ext, exts, n) == 0) {
      return true;
    }
    exts += n;
  }
  return false;
}

void load_gl_proc(void* proc_ptr, const char* name) {
  void* proc = (void*)eglGetProcAddress(name);
  if (proc == NULL) {
    wlr_log(WLR_ERROR, "FX RENDERER: eglGetProcAddress(%s) failed", name);
    abort();
  }
  *(void**)proc_ptr = proc;
}

void uniform_corner_radii_set(const struct shader_corner_radii* uniform, const struct fx_corner_fradii* corners) {
  glUniform1f(uniform->top_left, corners->top_left);
  glUniform1f(uniform->top_right, corners->top_right);
  glUniform1f(uniform->bottom_left, corners->bottom_left);
  glUniform1f(uniform->bottom_right, corners->bottom_right);
}
// Shaders

bool link_quad_program(struct quad_shader* shader, bool clip) {
  GLchar quad_src_part[2048];
  GLchar quad_src[sizeof(quad_src_part) + sizeof(corner_src) + 2];
  snprintf(quad_src_part, sizeof(quad_src_part), quad_frag_src, clip);
  snprintf(quad_src, sizeof(quad_src), "%s\n%s\n", quad_src_part, clip ? corner_alpha_src() : "");

  GLuint prog;
  shader->program = prog = link_program(quad_src);
  if (!shader->program) {
    return false;
  }

  shader->proj = glGetUniformLocation(prog, "proj");
  shader->color = glGetUniformLocation(prog, "color");
  shader->pos_attrib = glGetAttribLocation(prog, "pos");

  if (!clip) {
    return true;
  }
  shader->effects.clip_size = glGetUniformLocation(prog, "clip_size");
  shader->effects.clip_position = glGetUniformLocation(prog, "clip_position");
  shader->effects.clip_inside = glGetUniformLocation(prog, "clip_inside");
  shader->effects.clip_radius.top_left = glGetUniformLocation(prog, "clip_radius_top_left");
  shader->effects.clip_radius.top_right = glGetUniformLocation(prog, "clip_radius_top_right");
  shader->effects.clip_radius.bottom_left = glGetUniformLocation(prog, "clip_radius_bottom_left");
  shader->effects.clip_radius.bottom_right = glGetUniformLocation(prog, "clip_radius_bottom_right");
  shader->effects.corner_shape = glGetUniformLocation(prog, "umbriel_corner_shape");

  return true;
}

bool link_quad_grad_program(struct quad_grad_shader* shader, int max_len) {
  GLchar quad_src_part[2048];
  GLchar quad_src[4096];
  snprintf(quad_src_part, sizeof(quad_src_part), quad_grad_frag_src, max_len);
  snprintf(quad_src, sizeof(quad_src), "%s\n%s", quad_src_part, gradient_frag_src);

  GLuint prog;
  shader->program = prog = link_program(quad_src);
  if (!shader->program) {
    return false;
  }

  shader->proj = glGetUniformLocation(prog, "proj");
  shader->pos_attrib = glGetAttribLocation(prog, "pos");
  shader->size = glGetUniformLocation(prog, "size");
  shader->colors = glGetUniformLocation(prog, "colors");
  shader->degree = glGetUniformLocation(prog, "degree");
  shader->grad_box = glGetUniformLocation(prog, "grad_box");
  shader->linear = glGetUniformLocation(prog, "linear");
  shader->origin = glGetUniformLocation(prog, "origin");
  shader->count = glGetUniformLocation(prog, "count");
  shader->blend = glGetUniformLocation(prog, "blend");

  shader->max_len = max_len;

  return true;
}

bool link_quad_round_program(struct quad_round_shader* shader) {
  GLchar quad_src[sizeof(quad_round_frag_src) + sizeof(corner_src) + 1];
  snprintf(quad_src, sizeof(quad_src), "%s\n%s", quad_round_frag_src, corner_alpha_src());

  GLuint prog;
  shader->program = prog = link_program(quad_src);
  if (!shader->program) {
    return false;
  }

  shader->proj = glGetUniformLocation(prog, "proj");
  shader->color = glGetUniformLocation(prog, "color");
  shader->pos_attrib = glGetAttribLocation(prog, "pos");
  shader->size = glGetUniformLocation(prog, "size");
  shader->position = glGetUniformLocation(prog, "position");
  shader->radius.top_left = glGetUniformLocation(prog, "radius_top_left");
  shader->radius.top_right = glGetUniformLocation(prog, "radius_top_right");
  shader->radius.bottom_left = glGetUniformLocation(prog, "radius_bottom_left");
  shader->radius.bottom_right = glGetUniformLocation(prog, "radius_bottom_right");

  shader->clip_size = glGetUniformLocation(prog, "clip_size");
  shader->clip_position = glGetUniformLocation(prog, "clip_position");
  shader->clip_inside = glGetUniformLocation(prog, "clip_inside");
  shader->clip_radius.top_left = glGetUniformLocation(prog, "clip_radius_top_left");
  shader->clip_radius.top_right = glGetUniformLocation(prog, "clip_radius_top_right");
  shader->clip_radius.bottom_left = glGetUniformLocation(prog, "clip_radius_bottom_left");
  shader->clip_radius.bottom_right = glGetUniformLocation(prog, "clip_radius_bottom_right");
  shader->corner_shape = glGetUniformLocation(prog, "umbriel_corner_shape");

  return true;
}

bool link_border_program(struct border_shader* shader) {
  GLchar border_src[sizeof(border_frag_src) + sizeof(corner_src) + 1];
  snprintf(border_src, sizeof(border_src), "%s\n%s", border_frag_src, corner_alpha_src());

  GLuint prog;
  shader->program = prog = link_program(border_src);
  if (!shader->program) {
    return false;
  }

  shader->proj = glGetUniformLocation(prog, "proj");
  shader->color = glGetUniformLocation(prog, "color");
  shader->pos_attrib = glGetAttribLocation(prog, "pos");
  shader->clip_size = glGetUniformLocation(prog, "clip_size");
  shader->clip_position = glGetUniformLocation(prog, "clip_position");
  shader->inner_radius.top_left = glGetUniformLocation(prog, "inner_radius_top_left");
  shader->inner_radius.top_right = glGetUniformLocation(prog, "inner_radius_top_right");
  shader->inner_radius.bottom_left = glGetUniformLocation(prog, "inner_radius_bottom_left");
  shader->inner_radius.bottom_right = glGetUniformLocation(prog, "inner_radius_bottom_right");
  shader->seam_radius.top_left = glGetUniformLocation(prog, "seam_radius_top_left");
  shader->seam_radius.top_right = glGetUniformLocation(prog, "seam_radius_top_right");
  shader->seam_radius.bottom_left = glGetUniformLocation(prog, "seam_radius_bottom_left");
  shader->seam_radius.bottom_right = glGetUniformLocation(prog, "seam_radius_bottom_right");
  shader->outer_radius.top_left = glGetUniformLocation(prog, "outer_radius_top_left");
  shader->outer_radius.top_right = glGetUniformLocation(prog, "outer_radius_top_right");
  shader->outer_radius.bottom_left = glGetUniformLocation(prog, "outer_radius_bottom_left");
  shader->outer_radius.bottom_right = glGetUniformLocation(prog, "outer_radius_bottom_right");
  shader->inner_width = glGetUniformLocation(prog, "inner_width");
  shader->outer_width = glGetUniformLocation(prog, "outer_width");
  shader->inner_color = glGetUniformLocation(prog, "inner_color");
  shader->corner_shape = glGetUniformLocation(prog, "umbriel_corner_shape");

  return true;
}

bool link_quad_grad_round_program(struct quad_grad_round_shader* shader, int max_len) {
  GLchar quad_src_part[2048];
  GLchar quad_src[sizeof(quad_src_part) + sizeof(gradient_frag_src) + sizeof(corner_src) + 2];
  snprintf(quad_src_part, sizeof(quad_src_part), quad_grad_round_frag_src, max_len);
  snprintf(quad_src, sizeof(quad_src), "%s\n%s\n%s", quad_src_part, gradient_frag_src, corner_alpha_src());

  GLuint prog;
  shader->program = prog = link_program(quad_src);
  if (!shader->program) {
    return false;
  }

  shader->proj = glGetUniformLocation(prog, "proj");
  shader->color = glGetUniformLocation(prog, "color");
  shader->pos_attrib = glGetAttribLocation(prog, "pos");
  shader->size = glGetUniformLocation(prog, "size");
  shader->position = glGetUniformLocation(prog, "position");
  shader->radius.top_left = glGetUniformLocation(prog, "radius_top_left");
  shader->radius.top_right = glGetUniformLocation(prog, "radius_top_right");
  shader->radius.bottom_left = glGetUniformLocation(prog, "radius_bottom_left");
  shader->radius.bottom_right = glGetUniformLocation(prog, "radius_bottom_right");
  shader->corner_shape = glGetUniformLocation(prog, "umbriel_corner_shape");

  shader->grad_size = glGetUniformLocation(prog, "grad_size");
  shader->colors = glGetUniformLocation(prog, "colors");
  shader->degree = glGetUniformLocation(prog, "degree");
  shader->grad_box = glGetUniformLocation(prog, "grad_box");
  shader->linear = glGetUniformLocation(prog, "linear");
  shader->origin = glGetUniformLocation(prog, "origin");
  shader->count = glGetUniformLocation(prog, "count");
  shader->blend = glGetUniformLocation(prog, "blend");

  shader->max_len = max_len;

  return true;
}

bool link_tex_program(struct tex_shader* shader, enum fx_tex_shader_source source, bool effects, bool sample_clamp) {
  GLchar frag_src_part[sizeof(tex_frag_src)];
  GLchar frag_src[sizeof(tex_frag_src) + sizeof(corner_src) + sizeof(icc_lut_frag_src) + 3];
  snprintf(frag_src_part, sizeof(frag_src_part), tex_frag_src, source, effects, sample_clamp);
  snprintf(
      frag_src, sizeof(frag_src), "%s\n%s\n%s\n", frag_src_part, effects ? corner_alpha_src() : "", icc_lut_frag_src
  );

  GLuint prog;
  shader->program = prog = link_program(frag_src);
  if (!shader->program) {
    return false;
  }

  shader->proj = glGetUniformLocation(prog, "proj");
  shader->tex = glGetUniformLocation(prog, "tex");
  shader->alpha = glGetUniformLocation(prog, "alpha");
  shader->source_tf = glGetUniformLocation(prog, "source_tf");
  shader->source_tf_power = glGetUniformLocation(prog, "source_tf_power");
  shader->primaries_matrix = glGetUniformLocation(prog, "primaries_matrix");
  shader->lum_multiplier = glGetUniformLocation(prog, "lum_multiplier");
  shader->source_luminances = glGetUniformLocation(prog, "source_luminances");
  shader->target_tf = glGetUniformLocation(prog, "target_tf");
  shader->map_hdr_to_sdr = glGetUniformLocation(prog, "map_hdr_to_sdr");
  shader->source_lut = glGetUniformLocation(prog, "source_lut");
  shader->source_lut_dim = glGetUniformLocation(prog, "source_lut_dim");
  shader->pos_attrib = glGetAttribLocation(prog, "pos");
  shader->tex_proj = glGetUniformLocation(prog, "tex_proj");

  shader->has_region_mask = glGetUniformLocation(prog, "has_region_mask");
  shader->region_mask = glGetUniformLocation(prog, "region_mask");
  shader->region_mask_matrix = glGetUniformLocation(prog, "region_mask_matrix");
  shader->discard_transparent = glGetUniformLocation(prog, "discard_transparent");
  shader->sample_bounds = sample_clamp ? glGetUniformLocation(prog, "sample_bounds") : -1;

  if (!effects) {
    return true;
  }
  shader->effects.size = glGetUniformLocation(prog, "size");
  shader->effects.position = glGetUniformLocation(prog, "position");
  shader->effects.radius.top_left = glGetUniformLocation(prog, "radius_top_left");
  shader->effects.radius.top_right = glGetUniformLocation(prog, "radius_top_right");
  shader->effects.radius.bottom_left = glGetUniformLocation(prog, "radius_bottom_left");
  shader->effects.radius.bottom_right = glGetUniformLocation(prog, "radius_bottom_right");

  shader->effects.clip_size = glGetUniformLocation(prog, "clip_size");
  shader->effects.clip_position = glGetUniformLocation(prog, "clip_position");
  shader->effects.clip_inside = glGetUniformLocation(prog, "clip_inside");
  shader->effects.clip_radius.top_left = glGetUniformLocation(prog, "clip_radius_top_left");
  shader->effects.clip_radius.top_right = glGetUniformLocation(prog, "clip_radius_top_right");
  shader->effects.clip_radius.bottom_left = glGetUniformLocation(prog, "clip_radius_bottom_left");
  shader->effects.clip_radius.bottom_right = glGetUniformLocation(prog, "clip_radius_bottom_right");
  shader->effects.corner_shape = glGetUniformLocation(prog, "umbriel_corner_shape");

  return true;
}

bool link_output_program(struct output_shader* shader) {
  GLchar frag_src[sizeof(output_frag_src) + sizeof(icc_lut_frag_src) + 1];
  snprintf(frag_src, sizeof(frag_src), "%s\n%s", output_frag_src, icc_lut_frag_src);
  GLuint prog;
  shader->program = prog = link_program(frag_src);
  if (!shader->program) {
    return false;
  }

  shader->proj = glGetUniformLocation(prog, "proj");
  shader->tex_proj = glGetUniformLocation(prog, "tex_proj");
  shader->tex = glGetUniformLocation(prog, "tex");
  shader->copy_encoded_sdr = glGetUniformLocation(prog, "copy_encoded_sdr");
  shader->matrix = glGetUniformLocation(prog, "color_matrix");
  shader->inverse_eotf = glGetUniformLocation(prog, "inverse_eotf");
  shader->lut = glGetUniformLocation(prog, "lut");
  shader->lut_dim = glGetUniformLocation(prog, "lut_dim");
  shader->has_lut = glGetUniformLocation(prog, "has_lut");
  shader->icc_lut = glGetUniformLocation(prog, "icc_lut");
  shader->icc_lut_dim = glGetUniformLocation(prog, "icc_lut_dim");
  shader->pos_attrib = glGetAttribLocation(prog, "pos");
  return true;
}

bool link_box_shadow_program(struct box_shadow_shader* shader) {
  GLchar shadow_src[sizeof(box_shadow_frag_src) + sizeof(box_shadow_glsl_src) + sizeof(corner_src) + 1];
  snprintf(shadow_src, sizeof(shadow_src), "%s\n%s\n%s", box_shadow_frag_src, box_shadow_glsl_src, corner_alpha_src());

  GLuint prog;
  shader->program = prog = link_program(shadow_src);
  if (!shader->program) {
    return false;
  }
  shader->proj = glGetUniformLocation(prog, "proj");
  shader->color = glGetUniformLocation(prog, "color");
  shader->pos_attrib = glGetAttribLocation(prog, "pos");
  shader->position = glGetUniformLocation(prog, "position");
  shader->size = glGetUniformLocation(prog, "size");
  shader->blur_sigma = glGetUniformLocation(prog, "blur_sigma");
  shader->corner_radius = glGetUniformLocation(prog, "corner_radius");
  shader->clip_position = glGetUniformLocation(prog, "clip_position");
  shader->clip_inside = glGetUniformLocation(prog, "clip_inside");
  shader->clip_size = glGetUniformLocation(prog, "clip_size");
  shader->clip_radius.top_left = glGetUniformLocation(prog, "clip_radius_top_left");
  shader->clip_radius.top_right = glGetUniformLocation(prog, "clip_radius_top_right");
  shader->clip_radius.bottom_left = glGetUniformLocation(prog, "clip_radius_bottom_left");
  shader->clip_radius.bottom_right = glGetUniformLocation(prog, "clip_radius_bottom_right");
  shader->corner_shape = glGetUniformLocation(prog, "umbriel_corner_shape");

  return true;
}

bool link_blur1_program(struct blur_shader* shader) {
  GLuint prog;
  shader->program = prog = link_program(blur1_frag_src);
  if (!shader->program) {
    return false;
  }
  shader->proj = glGetUniformLocation(prog, "proj");
  shader->tex = glGetUniformLocation(prog, "tex");
  shader->pos_attrib = glGetAttribLocation(prog, "pos");
  shader->tex_proj = glGetUniformLocation(prog, "tex_proj");
  shader->radius = glGetUniformLocation(prog, "radius");
  shader->halfpixel = glGetUniformLocation(prog, "halfpixel");
  shader->sample_bounds = glGetUniformLocation(prog, "sample_bounds");

  return true;
}

// Links one variant of blur2.frag and loads the uniforms every variant shares.
static bool link_blur2_variant(struct blur2_with_effects_shader* shader, bool effects, int composite, bool corners) {
  GLchar frag_src_part[sizeof(blur2_frag_src) + 1];
  GLchar frag_src[sizeof(frag_src_part) + sizeof(box_shadow_glsl_src) + sizeof(corner_src) + 2];
  snprintf(frag_src_part, sizeof(frag_src_part), blur2_frag_src, effects, composite, corners);
  const bool shell = composite >= 2;
  snprintf(
      frag_src, sizeof(frag_src), "%s\n%s\n%s\n", frag_src_part, shell ? box_shadow_glsl_src : "",
      corners || shell ? corner_alpha_src() : ""
  );

  GLuint prog;
  shader->base.program = prog = link_program(frag_src);
  if (!shader->base.program) {
    return false;
  }

  shader->base.proj = glGetUniformLocation(prog, "proj");
  shader->base.tex = glGetUniformLocation(prog, "tex");
  shader->base.pos_attrib = glGetAttribLocation(prog, "pos");
  shader->base.tex_proj = glGetUniformLocation(prog, "tex_proj");
  shader->base.radius = glGetUniformLocation(prog, "radius");
  shader->base.halfpixel = glGetUniformLocation(prog, "halfpixel");
  shader->base.sample_bounds = glGetUniformLocation(prog, "sample_bounds");

  shader->linear = glGetUniformLocation(prog, "linear");
  shader->noise = glGetUniformLocation(prog, "noise");
  shader->brightness = glGetUniformLocation(prog, "brightness");
  shader->contrast = glGetUniformLocation(prog, "contrast");
  shader->saturation = glGetUniformLocation(prog, "saturation");

  return true;
}

bool link_blur2_program(struct blur_shader* shader) {
  struct blur2_with_effects_shader variant;
  if (!link_blur2_variant(&variant, false, false, false)) {
    return false;
  }
  *shader = variant.base;
  return true;
}

bool link_blur2_with_effects_program(struct blur2_with_effects_shader* shader) {
  return link_blur2_variant(shader, true, false, false);
}

static bool link_composite(struct blur2_composite_shader* shader, bool effects, bool corners, int variant) {
  if (!link_blur2_variant(&shader->blur, effects, variant, corners)) {
    return false;
  }
  GLuint prog = shader->blur.base.program;
  shader->alpha = glGetUniformLocation(prog, "alpha");
  shader->has_region_mask = glGetUniformLocation(prog, "has_region_mask");
  shader->region_mask = glGetUniformLocation(prog, "region_mask");
  shader->region_mask_matrix = glGetUniformLocation(prog, "region_mask_matrix");
  shader->clamp_level = glGetUniformLocation(prog, "clamp_level");

  shader->corners.size = glGetUniformLocation(prog, "size");
  shader->corners.position = glGetUniformLocation(prog, "position");
  shader->corners.radius.top_left = glGetUniformLocation(prog, "radius_top_left");
  shader->corners.radius.top_right = glGetUniformLocation(prog, "radius_top_right");
  shader->corners.radius.bottom_left = glGetUniformLocation(prog, "radius_bottom_left");
  shader->corners.radius.bottom_right = glGetUniformLocation(prog, "radius_bottom_right");

  shader->corners.clip_size = glGetUniformLocation(prog, "clip_size");
  shader->corners.clip_position = glGetUniformLocation(prog, "clip_position");
  shader->corners.clip_inside = glGetUniformLocation(prog, "clip_inside");
  shader->corners.clip_radius.top_left = glGetUniformLocation(prog, "clip_radius_top_left");
  shader->corners.clip_radius.top_right = glGetUniformLocation(prog, "clip_radius_top_right");
  shader->corners.clip_radius.bottom_left = glGetUniformLocation(prog, "clip_radius_bottom_left");
  shader->corners.clip_radius.bottom_right = glGetUniformLocation(prog, "clip_radius_bottom_right");
  shader->corners.corner_shape = glGetUniformLocation(prog, "umbriel_corner_shape");

  return true;
}

bool link_blur2_composite_program(struct blur2_composite_shader* shader, bool effects, bool corners) {
  return link_composite(shader, effects, corners, 1);
}

bool link_shell_composite_program(struct shell_composite_shader* shader, bool blur) {
  if (!link_composite(&shader->composite, blur, false, blur ? 2 : 3)) {
    return false;
  }
  GLuint program = shader->composite.blur.base.program;
  shader->local = glGetUniformLocation(program, "local");
  shader->extent = glGetUniformLocation(program, "extent");
  shader->bar = glGetUniformLocation(program, "bar");
  shader->radii = glGetUniformLocation(program, "radii");
  shader->card = glGetUniformLocation(program, "card");
  shader->style = glGetUniformLocation(program, "style");
  shader->shadow = glGetUniformLocation(program, "shadow");
  shader->shadow_color = glGetUniformLocation(program, "shadow_color");
  shader->corner_shape = glGetUniformLocation(program, "umbriel_corner_shape");
  shader->tint = glGetUniformLocation(program, "tint");
  shader->outline = glGetUniformLocation(program, "outline");
  shader->shell_mask = glGetUniformLocation(program, "shell_mask");
  shader->mask_box = glGetUniformLocation(program, "mask_box");
  return true;
}
