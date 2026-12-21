#define EFFECTS % d
#define COMPOSITE % d
#define CORNERS % d

#if !defined(EFFECTS) || !defined(COMPOSITE) || !defined(CORNERS)
#error "Missing shader preamble"
#endif

// Unconditional highp: some drivers (NVIDIA) pick mediump through
// GL_FRAGMENT_PRECISION_HIGH even when highp exists, which breaks the noise hash.
precision highp float;

varying highp vec2 v_texcoord;
uniform sampler2D tex;

uniform float radius;
uniform vec2 halfpixel;
uniform vec4 sample_bounds;

#if EFFECTS
uniform float brightness;
uniform float contrast;
uniform float saturation;
uniform float noise;
// wlr_color_transfer_function of SDR values in a linear work buffer, or 0 when
// it is already encoded
#define TRANSFER_FUNCTION_SRGB 1
#define TRANSFER_FUNCTION_GAMMA22 8
uniform int linear;

float srgb_channel_to_linear(float x) { return x > 0.04045 ? pow((x + 0.055) / 1.055, 2.4) : x / 12.92; }

vec3 srgb_color_to_linear(vec3 color) {
  return vec3(srgb_channel_to_linear(color.r), srgb_channel_to_linear(color.g), srgb_channel_to_linear(color.b));
}

float linear_channel_to_srgb(float x) { return x > 0.0031308 ? 1.055 * pow(x, 1.0 / 2.4) - 0.055 : 12.92 * x; }

vec3 linear_color_to_srgb(vec3 color) {
  return vec3(linear_channel_to_srgb(color.r), linear_channel_to_srgb(color.g), linear_channel_to_srgb(color.b));
}

mat4 brightnessMatrix() {
  float b = brightness - 1.0;
  // clang-format off
  return mat4(1, 0, 0, 0,
              0, 1, 0, 0,
              0, 0, 1, 0,
              b, b, b, 1);
  // clang-format on
}

mat4 contrastMatrix() {
  float t = (1.0 - contrast) / 2.0;
  // clang-format off
  return mat4(contrast, 0, 0, 0,
              0, contrast, 0, 0,
              0, 0, contrast, 0,
              t, t, t, 1);
  // clang-format on
}

mat4 saturationMatrix() {
  vec3 luminance = vec3(0.3086, 0.6094, 0.0820) * (1.0 - saturation);
  vec3 red = vec3(luminance.x);
  red.x += saturation;
  vec3 green = vec3(luminance.y);
  green.y += saturation;
  vec3 blue = vec3(luminance.z);
  blue.z += saturation;
  // clang-format off
  return mat4(red, 0,
              green, 0,
              blue, 0,
              0, 0, 0, 1);
  // clang-format on
}

float noiseAmount(vec2 p) {
  vec3 p3 = fract(vec3(p.xyx) * 1689.1984);
  p3 += dot(p3, p3.yzx + 33.33);
  float hash = fract((p3.x + p3.y) * p3.z);
  return (mod(hash, 1.0) - 0.5) * noise;
}
#endif

#if COMPOSITE
// The final upsample draws straight into the pass target, in place of storing
// the full-resolution level and drawing that as a texture. An 8-bit level
// would clamp to [0, 1] before alpha and corners scale it, so `clamp_level`
// reproduces that; a half-float level keeps the range.
uniform float alpha;
uniform int clamp_level;

#if CORNERS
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

float corner_alpha(
    vec2 size, vec2 position, bool is_cutout, float radius_tl, float radius_tr, float radius_bl, float radius_br
);
#endif
#endif

#if COMPOSITE == 2
// Physical coordinates: bar depth, perimeter width, corner radius, shadow reach.
uniform vec4 shell;
uniform vec4 card; // left, right, revealed depth, shadow offset
uniform vec2 extent;
uniform vec4 tint;
uniform vec4 outline;

float shell_distance(vec2 p) {
  float r = shell.z;
  float y = p.y - shell.x;
  float x = max(card.x - p.x, p.x - card.y);
  float k = min(r, 0.5 * card.z);
  // Opposite quarter circles meet a straight side. At zero reveal this reduces to the bar edge.
  vec2 end = vec2(x, y - card.z) + k;
  float d = y < k ? k - length(max(vec2(k - x, k - y), 0.0)) : length(max(end, 0.0)) + min(max(end.x, end.y), 0.0) - k;
  d = min(y, d);
  if (shell.y > 0.0) {
    vec2 q = min(p, extent - p) - shell.y;
    q.y = min(y, extent.y - p.y - shell.y);
    float hole = r - length(max(vec2(r) - q, 0.0));
    d = min(d, min(hole, min(q.x, q.y)));
  }
  return d;
}

vec4 shell_pixel(vec4 backdrop) {
  vec2 p = gl_FragCoord.xy;
  float d = shell_distance(p);
  float coverage = clamp(0.5 - d, 0.0, 1.0);
  float shadow = 0.45 * (1.0 - smoothstep(-shell.w, shell.w, shell_distance(p - vec2(0.0, card.w))));
  vec3 fill = mix(backdrop.rgb, tint.rgb, tint.a);
  fill = mix(fill, outline.rgb, outline.a * clamp(d + 1.5, 0.0, 1.0));
  return vec4(fill * coverage, coverage + (1.0 - coverage) * shadow);
}
#endif

vec4 sample_texel(vec2 uv) { return texture2D(tex, clamp(uv, sample_bounds.xy, sample_bounds.zw)); }

void main() {
  vec2 uv = v_texcoord / 2.0;

  vec4 sum = sample_texel(uv + vec2(-halfpixel.x * 2.0, 0.0) * radius);

  sum += sample_texel(uv + vec2(-halfpixel.x, halfpixel.y) * radius) * 2.0;
  sum += sample_texel(uv + vec2(0.0, halfpixel.y * 2.0) * radius);
  sum += sample_texel(uv + vec2(halfpixel.x, halfpixel.y) * radius) * 2.0;
  sum += sample_texel(uv + vec2(halfpixel.x * 2.0, 0.0) * radius);
  sum += sample_texel(uv + vec2(halfpixel.x, -halfpixel.y) * radius) * 2.0;
  sum += sample_texel(uv + vec2(0.0, -halfpixel.y * 2.0) * radius);
  sum += sample_texel(uv + vec2(-halfpixel.x, -halfpixel.y) * radius) * 2.0;

  vec4 color = sum / 12.0;

#if EFFECTS
  float color_alpha = color.a;
  // Blur controls are defined for gamma-encoded content. Convert FP16 linear
  // work-buffer samples so HDR rendering preserves the SDR blur appearance.
  if (linear == TRANSFER_FUNCTION_GAMMA22 && color_alpha != 0.0) {
    color.rgb = pow(max(color.rgb / color_alpha, vec3(0.0)), vec3(1.0 / 2.2)) * color_alpha;
  } else if (linear == TRANSFER_FUNCTION_SRGB && color_alpha != 0.0) {
    color.rgb = linear_color_to_srgb(max(color.rgb / color_alpha, vec3(0.0))) * color_alpha;
  }
  // Do *not* transpose the combined matrix when multiplying
  color = brightnessMatrix() * contrastMatrix() * saturationMatrix() * color;
  color.xyz += noiseAmount(v_texcoord);
  if (linear == TRANSFER_FUNCTION_GAMMA22 && color_alpha != 0.0) {
    color.rgb = pow(max(color.rgb / color_alpha, vec3(0.0)), vec3(2.2)) * color_alpha;
  } else if (linear == TRANSFER_FUNCTION_SRGB && color_alpha != 0.0) {
    color.rgb = srgb_color_to_linear(color.rgb / color_alpha) * color_alpha;
  }
#endif

#if COMPOSITE
  if (clamp_level != 0) {
    color = clamp(color, 0.0, 1.0);
  }
#if CORNERS
  float quad_corner_alpha =
      corner_alpha(size, position, false, radius_top_left, radius_top_right, radius_bottom_left, radius_bottom_right);
  float clip_corner_alpha = corner_alpha(
      clip_size, clip_position, !clip_inside, clip_radius_top_left, clip_radius_top_right, clip_radius_bottom_left,
      clip_radius_bottom_right
  );
  gl_FragColor = color * alpha * quad_corner_alpha * clip_corner_alpha;
#elif COMPOSITE == 2
  gl_FragColor = shell_pixel(color) * alpha;
#else
  gl_FragColor = color * alpha;
#endif
#else
  gl_FragColor = color;
#endif
}
