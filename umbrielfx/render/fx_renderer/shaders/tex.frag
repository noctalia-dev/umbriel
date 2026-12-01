#define SOURCE % d
#define EFFECTS % d
#define SAMPLE_CLAMP % d
#define DOWNSAMPLE % d

#define SOURCE_TEXTURE_RGBA 1
#define SOURCE_TEXTURE_RGBX 2
#define SOURCE_TEXTURE_EXTERNAL 3

#if !defined(SOURCE) || !defined(EFFECTS) || !defined(SAMPLE_CLAMP) || !defined(DOWNSAMPLE)
#error "Missing shader preamble"
#endif

#if SOURCE == SOURCE_TEXTURE_EXTERNAL
#extension GL_OES_EGL_image_external : require
#endif

// Unconditional highp: some drivers (NVIDIA) pick mediump through
// GL_FRAGMENT_PRECISION_HIGH even when highp exists, which breaks PQ decoding.
precision highp float;

varying vec2 v_texcoord;

#if SOURCE == SOURCE_TEXTURE_EXTERNAL
uniform samplerExternalOES tex;
#elif SOURCE == SOURCE_TEXTURE_RGBA || SOURCE == SOURCE_TEXTURE_RGBX
uniform sampler2D tex;
#endif

uniform float alpha;
uniform int source_tf;
uniform float source_tf_power;
uniform mat3 primaries_matrix;
uniform float lum_multiplier;
uniform vec2 source_luminances;
uniform int target_tf;
uniform bool map_hdr_to_sdr;
uniform sampler2D source_lut;
uniform float source_lut_dim;

#define TRANSFER_FUNCTION_PASSTHROUGH 0
#define TRANSFER_FUNCTION_SRGB 1
#define TRANSFER_FUNCTION_ST2084_PQ 2
#define TRANSFER_FUNCTION_EXT_LINEAR 4
#define TRANSFER_FUNCTION_GAMMA22 8
#define TRANSFER_FUNCTION_BT1886 16
#define TRANSFER_FUNCTION_POWER 32
#define TRANSFER_FUNCTION_LUT 64
#define TRANSFER_FUNCTION_ICC_LUT 128

vec3 sample_icc_lut(sampler2D table, float dim, vec3 rgb);

#if EFFECTS
uniform vec2 size;
uniform vec2 position;
uniform float radius_top_left;
uniform float radius_top_right;
uniform float radius_bottom_left;
uniform float radius_bottom_right;

uniform vec2 clip_size;
uniform vec2 clip_position;
uniform bool clip_inside;
uniform float clip_radius_top_left;
uniform float clip_radius_top_right;
uniform float clip_radius_bottom_left;
uniform float clip_radius_bottom_right;
#endif

uniform float discard_transparent;

#if SAMPLE_CLAMP
// Normalized texel range the fragment may sample: xy is the first sampled texel
// center, zw the last. Source snapping and fractional filtering can reach past
// an interior crop, including its integer edges. Clamp to the retained texel
// centers so the client's transparent CSD margin cannot bleed into the content.
uniform vec4 sample_bounds;
#define SAMPLE_AT(uv) clamp((uv), sample_bounds.xy, sample_bounds.zw)
#else
#define SAMPLE_AT(uv) (uv)
#endif

#if DOWNSAMPLE
// Source footprint in texels, limited to four texels wide on either axis.
uniform vec2 box_ratio;
uniform vec2 box_texture_size;
// The curve a passthrough pass's content is in (0 when the pass converts). A passthrough draw converts nothing, so
// `source_tf` says the pass is passthrough and `box_tf` says whether its content is encoded or already linear.
uniform int box_tf;
#endif

vec4 sample_texel(vec2 uv) {
#if SOURCE == SOURCE_TEXTURE_RGBA || SOURCE == SOURCE_TEXTURE_EXTERNAL
  return texture2D(tex, SAMPLE_AT(uv));
#elif SOURCE == SOURCE_TEXTURE_RGBX
  return vec4(texture2D(tex, SAMPLE_AT(uv)).rgb, 1.0);
#endif
}

float srgb_channel_to_linear(float x) { return x > 0.04045 ? pow((x + 0.055) / 1.055, 2.4) : x / 12.92; }

vec3 srgb_color_to_linear(vec3 color) {
  return vec3(srgb_channel_to_linear(color.r), srgb_channel_to_linear(color.g), srgb_channel_to_linear(color.b));
}

vec3 pq_color_to_linear(vec3 color) {
  float inv_m1 = 1.0 / 0.1593017578125;
  float inv_m2 = 1.0 / 78.84375;
  float c1 = 0.8359375;
  float c2 = 18.8515625;
  float c3 = 18.6875;
  vec3 power = pow(color, vec3(inv_m2));
  vec3 num = max(power - c1, 0.0);
  vec3 denom = c2 - c3 * power;
  return pow(num / denom, vec3(inv_m1));
}

vec3 bt1886_color_to_linear(vec3 color) {
  float l_min = source_luminances.x;
  float l_max = source_luminances.y;
  float lb = pow(l_min, 1.0 / 2.4);
  float lw = pow(l_max, 1.0 / 2.4);
  float a = pow(lw - lb, 2.4);
  float b = lb / (lw - lb);
  vec3 luminance = a * pow(color + vec3(b), vec3(2.4));
  return (luminance - l_min) / (l_max - l_min);
}

float linear_channel_to_srgb(float x) { return x > 0.0031308 ? 1.055 * pow(x, 1.0 / 2.4) - 0.055 : 12.92 * x; }

vec3 linear_color_to_srgb(vec3 color) {
  return vec3(linear_channel_to_srgb(color.r), linear_channel_to_srgb(color.g), linear_channel_to_srgb(color.b));
}

float unpack_source_lut(vec2 encoded) {
  vec2 bytes = floor(encoded * 255.0 + 0.5);
  return (bytes.x * 256.0 + bytes.y) / 65535.0;
}

// 3x1D decode for a transfer curve with no analytic form. Each channel owns a
// row; the table is sampled with the same 16-bit packing the output LUT uses.
float sample_source_lut(float value, float row) {
  float position = clamp(value, 0.0, 1.0) * (source_lut_dim - 1.0);
  float lower = floor(position);
  float upper = min(lower + 1.0, source_lut_dim - 1.0);
  float y = (row + 0.5) / 3.0;
  float a = unpack_source_lut(texture2D(source_lut, vec2((lower + 0.5) / source_lut_dim, y)).ra);
  float b = unpack_source_lut(texture2D(source_lut, vec2((upper + 0.5) / source_lut_dim, y)).ra);
  return mix(a, b, position - lower);
}

vec3 linear_color_to_gamma22(vec3 color) { return pow(max(color, vec3(0.0)), vec3(1.0 / 2.2)); }

vec3 hdr_to_sdr(vec3 color) {
  // Retain shadows and midtones, then roll highlights toward SDR peak with a
  // continuous Reinhard shoulder. Scaling the triplet retains channel ratios
  // instead of turning distinct bright colors into independently clipped ones.
  const float knee = 0.8;
  float peak = max(max(color.r, color.g), color.b);
  if (peak <= knee) {
    return color;
  }
  float excess = peak - knee;
  float mapped_peak = knee + excess / (1.0 + excess / (1.0 - knee));
  return color * (mapped_peak / peak);
}

vec3 straight_rgb(vec4 color) { return color.a == 0.0 ? vec3(0.0) : color.rgb / color.a; }

vec3 decode_rgb(vec3 rgb, int tf) {
  // Extended-linear negative channels carry colors outside the source gamut.
  // Preserve them through the primary conversion and linear blend buffer.
  if (tf != TRANSFER_FUNCTION_EXT_LINEAR) {
    rgb = max(rgb, vec3(0.0));
  }

  if (source_tf == TRANSFER_FUNCTION_ICC_LUT) {
    // The inverse atlas packs extended linear sRGB in [-1, 2].
    rgb = sample_icc_lut(source_lut, source_lut_dim, rgb) * 3.0 - 1.0;
  } else if (source_tf == TRANSFER_FUNCTION_LUT) {
    rgb = vec3(sample_source_lut(rgb.r, 0.0), sample_source_lut(rgb.g, 1.0), sample_source_lut(rgb.b, 2.0));
  } else if (tf == TRANSFER_FUNCTION_SRGB) {
    rgb = srgb_color_to_linear(rgb);
  } else if (tf == TRANSFER_FUNCTION_ST2084_PQ) {
    rgb = pq_color_to_linear(rgb);
  } else if (tf == TRANSFER_FUNCTION_GAMMA22) {
    rgb = pow(rgb, vec3(2.2));
  } else if (tf == TRANSFER_FUNCTION_POWER) {
    rgb = pow(rgb, vec3(source_tf_power));
  } else if (tf == TRANSFER_FUNCTION_BT1886) {
    rgb = bt1886_color_to_linear(rgb);
  }

  return rgb;
}

vec3 encode_rgb(vec3 rgb) {
  rgb *= lum_multiplier;
  rgb = primaries_matrix * rgb;
  if (map_hdr_to_sdr) {
    rgb = hdr_to_sdr(rgb);
  }
  if (target_tf == TRANSFER_FUNCTION_SRGB) {
    rgb = linear_color_to_srgb(max(rgb, vec3(0.0)));
  } else if (target_tf == TRANSFER_FUNCTION_GAMMA22) {
    rgb = linear_color_to_gamma22(rgb);
  }

  return rgb;
}

#if DOWNSAMPLE
vec4 sample_linear(vec2 uv) {
  vec4 color = sample_texel(uv);
  int tf = source_tf == TRANSFER_FUNCTION_PASSTHROUGH ? box_tf : source_tf;
  return vec4(decode_rgb(straight_rgb(color), tf) * color.a, color.a);
}

vec4 encode_linear(vec4 color) {
  vec3 rgb = straight_rgb(color);
  if (source_tf != TRANSFER_FUNCTION_PASSTHROUGH) {
    rgb = encode_rgb(rgb);
  } else if (box_tf == TRANSFER_FUNCTION_SRGB) {
    rgb = linear_color_to_srgb(max(rgb, vec3(0.0)));
  }
  return vec4(rgb * color.a, color.a);
}

// A four-texel footprint can straddle five texels when its edge is fractional.
void box_axis_sample(int index, float ratio, float coord, float size, out float uv, out float weight) {
  float lo = coord * size - 0.5 * ratio;
  float texel = floor(lo) + float(index);
  weight = min(lo + ratio, texel + 1.0) - max(lo, texel);
  uv = (texel + 0.5) / size;
}

vec4 sample_box() {
  vec4 acc = vec4(0.0);
  for (int y = 0; y < 5; y++) {
    float uv_y, weight_y;
    box_axis_sample(y, box_ratio.y, v_texcoord.y, box_texture_size.y, uv_y, weight_y);
    if (weight_y <= 0.0) {
      continue;
    }
    for (int x = 0; x < 5; x++) {
      float uv_x, weight_x;
      box_axis_sample(x, box_ratio.x, v_texcoord.x, box_texture_size.x, uv_x, weight_x);
      if (weight_x <= 0.0) {
        continue;
      }
      acc += (weight_x * weight_y) * sample_linear(vec2(uv_x, uv_y));
    }
  }
  return encode_linear(acc / (box_ratio.x * box_ratio.y));
}
#endif

// Source color converted for the pass. Downsampling averages the box in linear
// light: averaging encoded values darkens every partially covered pixel, which
// thins light text on dark backgrounds and fattens dark text on light ones.
vec4 sample_converted() {
#if DOWNSAMPLE
  return sample_box();
#else
  vec4 color = sample_texel(v_texcoord);
  if (source_tf == TRANSFER_FUNCTION_PASSTHROUGH) {
    return color;
  }
  vec3 rgb = encode_rgb(decode_rgb(straight_rgb(color), source_tf));
  return vec4(rgb * color.a, color.a);
#endif
}

#if EFFECTS
float corner_alpha(
    vec2 size, vec2 position, bool is_cutout, float radius_tl, float radius_tr, float radius_bl, float radius_br
);
#endif

void main() {
  vec4 color = sample_converted();
#if EFFECTS
  float quad_corner_alpha =
      corner_alpha(size, position, false, radius_top_left, radius_top_right, radius_bottom_left, radius_bottom_right);

  // Clipping
  float clip_corner_alpha = corner_alpha(
      clip_size, clip_position, !clip_inside, clip_radius_top_left, clip_radius_top_right, clip_radius_bottom_left,
      clip_radius_bottom_right
  );

  gl_FragColor = color * alpha * quad_corner_alpha * clip_corner_alpha;
#else
  gl_FragColor = color * alpha;
#endif

  if (gl_FragColor.a < discard_transparent) {
    discard;
  }
}
