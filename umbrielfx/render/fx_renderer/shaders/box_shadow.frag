precision highp float;

varying vec4 v_color;
varying vec2 v_texcoord;

uniform vec2 position;
uniform vec2 size;
uniform float blur_sigma;
uniform float corner_radius;
uniform vec2 clip_position;
uniform bool clip_inside;
uniform vec2 clip_size;
uniform float clip_radius_top_left;
uniform float clip_radius_top_right;
uniform float clip_radius_bottom_left;
uniform float clip_radius_bottom_right;

float roundedBoxShadow(vec2 lower, vec2 upper, vec2 point, float sigma, float corner_radius);

float rounded_rect_distance(
    vec2 size, vec2 position, float radius_tl, float radius_tr, float radius_bl, float radius_br
);

void main() {
  float shadow_alpha;
  if (blur_sigma <= 0.0) {
    shadow_alpha = v_color.a;
  } else {
    shadow_alpha =
        v_color.a * roundedBoxShadow(position, position + size, gl_FragCoord.xy, blur_sigma * 0.5, corner_radius);
  }

  // Clipping
  float distance = rounded_rect_distance(
      clip_size, clip_position, clip_radius_top_left, clip_radius_top_right, clip_radius_bottom_left,
      clip_radius_bottom_right
  );
  float clip_corner_alpha = smoothstep(-0.5, 0.5, distance);
  if (clip_inside) {
    clip_corner_alpha = 1.0 - clip_corner_alpha;
  }

  gl_FragColor = vec4(v_color.rgb, shadow_alpha * clip_corner_alpha);
}
