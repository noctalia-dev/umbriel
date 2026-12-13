uniform int corner_shape;

float corner_shadow_x_extent(float corner, float delta) {
  if (corner_shape == 1) {
    float t = min(-delta / corner, 1.0);
    float t2 = t * t;
    return corner * sqrt(sqrt(max(0.0, 1.0 - t2 * t2)));
  }
  return sqrt(max(0.0, corner * corner - delta * delta));
}

float rounded_rect_distance(
    vec2 size, vec2 position, float radius_tl, float radius_tr, float radius_bl, float radius_br
) {
  vec2 relative_pos = gl_FragCoord.xy - position;
  vec2 centered_pos = relative_pos - size * 0.5;

  float radius;
  if (centered_pos.x < 0.0) {
    radius = centered_pos.y < 0.0 ? radius_tl : radius_bl;
  } else {
    radius = centered_pos.y < 0.0 ? radius_tr : radius_br;
  }

  vec2 q = abs(centered_pos) - size * 0.5 + radius;
  if (corner_shape != 1) {
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - radius;
  }

  vec2 m = max(q, 0.0);
  float scale = max(m.x, m.y);
  if (scale <= 0.0) {
    return min(max(q.x, q.y), 0.0) - radius;
  }

  vec2 u = m / scale;
  vec2 u2 = u * u;
  vec2 u4 = u2 * u2;
  float sum4 = u4.x + u4.y;
  float s2 = sqrt(sum4);
  float s4 = sqrt(s2);
  float grad = sqrt(u4.x * u2.x + u4.y * u2.y);
  return (scale * s4 - radius) * (s2 * s4) / grad;
}

// Returns 0.0 outside and 1.0 inside the rounded rectangle. A cutout reverses
// the result so the rectangle interior becomes transparent.
float corner_alpha(
    vec2 size, vec2 position, bool is_cutout, float radius_tl, float radius_tr, float radius_bl, float radius_br
) {
  float dist = rounded_rect_distance(size, position, radius_tl, radius_tr, radius_bl, radius_br);
  float result = smoothstep(-0.5, 0.5, dist);
  return is_cutout ? result : 1.0 - result;
}
