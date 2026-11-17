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
#define SAMPLE_UV clamp(v_texcoord, sample_bounds.xy, sample_bounds.zw)
#define SAMPLE_AT(uv) clamp((uv), sample_bounds.xy, sample_bounds.zw)
#else
#define SAMPLE_UV v_texcoord
#define SAMPLE_AT(uv) (uv)
#endif

#if DOWNSAMPLE
// Area (box) average for a minified source. Along each axis independently, up
// to 4:1 every texel the fragment's footprint touches is fetched at its center
// and weighted by the area it covers (box_ratio texels per pixel, at least
// one). Above 4:1 on an axis, `taps` bilinear samples at ratio/taps texel steps
// tile that axis instead, which bounds the cost of thumbnails.
uniform vec2 box_ratio;
uniform vec2 box_texture_size;
uniform vec2 taps;
uniform vec2 tap_step;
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

// Premultiplied source color to premultiplied linear light, before any
// luminance, primaries or target encoding is applied.
vec4 decode_color(vec4 color) {
  float color_alpha = color.a;
  vec3 rgb = color_alpha == 0.0 ? vec3(0.0) : color.rgb / color_alpha;
  // Extended-linear negative channels carry colors outside the source gamut.
  // Preserve them through the primary conversion and linear blend buffer.
  if (source_tf != TRANSFER_FUNCTION_EXT_LINEAR) {
    rgb = max(rgb, vec3(0.0));
  }

  if (source_tf == TRANSFER_FUNCTION_ICC_LUT) {
    // The inverse atlas packs extended linear sRGB in [-1, 2].
    rgb = sample_icc_lut(source_lut, source_lut_dim, rgb) * 3.0 - 1.0;
  } else if (source_tf == TRANSFER_FUNCTION_LUT) {
    rgb = vec3(sample_source_lut(rgb.r, 0.0), sample_source_lut(rgb.g, 1.0), sample_source_lut(rgb.b, 2.0));
  } else if (source_tf == TRANSFER_FUNCTION_SRGB) {
    rgb = srgb_color_to_linear(rgb);
  } else if (source_tf == TRANSFER_FUNCTION_ST2084_PQ) {
    rgb = pq_color_to_linear(rgb);
  } else if (source_tf == TRANSFER_FUNCTION_GAMMA22) {
    rgb = pow(rgb, vec3(2.2));
  } else if (source_tf == TRANSFER_FUNCTION_POWER) {
    rgb = pow(rgb, vec3(source_tf_power));
  } else if (source_tf == TRANSFER_FUNCTION_BT1886) {
    rgb = bt1886_color_to_linear(rgb);
  }

  return vec4(rgb * color_alpha, color_alpha);
}

// Premultiplied linear light from decode_color() to the pass's target.
vec4 encode_color(vec4 color) {
  float color_alpha = color.a;
  vec3 rgb = color_alpha == 0.0 ? vec3(0.0) : color.rgb / color_alpha;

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

  return vec4(rgb * color_alpha, color_alpha);
}

vec4 convert_color(vec4 color) {
  if (source_tf == TRANSFER_FUNCTION_PASSTHROUGH) {
    return color;
  }
  return encode_color(decode_color(color));
}

#if DOWNSAMPLE
// The box averages in linear light, so a passthrough draw still needs a curve: its content is already in the pass's
// own target space, which `box_tf` names. That space is only ever an SDR swapchain, which the compositor writes
// sRGB-encoded, or extended linear, which is already linear and needs no curve (treating it as encoded
// over-brightens every mixed pixel). The output's gamma 2.2 SDR transfer is not the swapchain curve, so it never
// reaches a passthrough draw.
vec4 passthrough_to_linear(vec4 color) {
  float color_alpha = color.a;
  vec3 rgb = color_alpha == 0.0 ? vec3(0.0) : color.rgb / color_alpha;
  if (box_tf == TRANSFER_FUNCTION_SRGB) {
    rgb = srgb_color_to_linear(max(rgb, vec3(0.0)));
  }
  return vec4(rgb * color_alpha, color_alpha);
}

vec4 linear_to_passthrough(vec4 color) {
  float color_alpha = color.a;
  vec3 rgb = color_alpha == 0.0 ? vec3(0.0) : color.rgb / color_alpha;
  if (box_tf == TRANSFER_FUNCTION_SRGB) {
    rgb = linear_color_to_srgb(max(rgb, vec3(0.0)));
  }
  return vec4(rgb * color_alpha, color_alpha);
}

vec4 sample_linear(vec2 uv) {
  vec4 color = sample_texel(uv);
  if (source_tf == TRANSFER_FUNCTION_PASSTHROUGH) {
    return passthrough_to_linear(color);
  }
  return decode_color(color);
}

vec4 encode_linear(vec4 color) {
  if (source_tf == TRANSFER_FUNCTION_PASSTHROUGH) {
    return linear_to_passthrough(color);
  }
  return encode_color(color);
}
#endif

#if DOWNSAMPLE
// One axis of a footprint: up to 4:1 every texel center the axis touches, with
// the weight of the area it covers; above that `taps` bilinear samples at
// ratio/taps texel steps. `box_ratio` texels per pixel, at least one.
void box_axis_sample(
    int index, float ratio, float taps, float coord, float size, float step, out float uv, out float weight
) {
  if (ratio <= 4.0) {
    float lo = coord * size - 0.5 * ratio;
    float texel = floor(lo) + float(index);
    weight = min(lo + ratio, texel + 1.0) - max(lo, texel);
    uv = (texel + 0.5) / size;
  } else {
    weight = float(index) < taps ? 1.0 / taps : 0.0;
    uv = coord + (float(index) + 0.5 - taps * 0.5) * step;
  }
}

// Exact area average on every axis within 4:1: each texel is fetched at its
// center, where the bilinear filter returns it unmixed, and decoded before it
// is weighted, so encoded values are never blended and the result conserves
// coverage at every ratio and phase. Above 4:1 on an axis the tap grid tiles
// that axis instead, which bounds the cost of thumbnails. The axes dispatch
// independently, so an anisotropic draw stays exact on the axis it can.
vec4 sample_box() {
  vec4 acc = vec4(0.0);
  for (int y = 0; y < 5; y++) {
    float uv_y, weight_y;
    box_axis_sample(y, box_ratio.y, taps.y, v_texcoord.y, box_texture_size.y, tap_step.y, uv_y, weight_y);
    if (weight_y <= 0.0) {
      continue;
    }
    for (int x = 0; x < 5; x++) {
      float uv_x, weight_x;
      box_axis_sample(x, box_ratio.x, taps.x, v_texcoord.x, box_texture_size.x, tap_step.x, uv_x, weight_x);
      if (weight_x <= 0.0) {
        continue;
      }
      acc += (weight_x * weight_y) * sample_linear(vec2(uv_x, uv_y));
    }
  }
  // A texel-path axis normalizes by the whole covered area, a tap-path axis by
  // its unit sample weights.
  float norm_x = box_ratio.x <= 4.0 ? box_ratio.x : 1.0;
  float norm_y = box_ratio.y <= 4.0 ? box_ratio.y : 1.0;
  return encode_linear(acc / (norm_x * norm_y));
}
#endif

// Source color converted for the pass. Downsampling averages the box in linear
// light: averaging encoded values darkens every partially covered pixel, which
// thins light text on dark backgrounds and fattens dark text on light ones.
vec4 sample_converted() {
#if DOWNSAMPLE
  return sample_box();
#else
  return convert_color(sample_texel(SAMPLE_UV));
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
