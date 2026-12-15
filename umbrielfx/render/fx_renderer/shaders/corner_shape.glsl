// Corner curve shared by every rounded shader, effect programs included, so every name carries the umbriel_ prefix.
// UMBRIEL_SMOOTH_CORNER_EXTENT is defined by the C side (corner_shape.h).

// 0 draws smooth corners, 1 plain circular arcs.
uniform int umbriel_corner_shape;

// Smooth corners blend into a circular arc as r grows from a quarter to half of the shorter side, so circles and pills
// stay circles. Pinned by umbrielfx/tests/effects.c (corner-shape).
float umbriel_corner_circle_weight(float r, float half_min) {
  return umbriel_corner_shape == 1 || half_min <= 0.0 ? 1.0 : smoothstep(0.5, 1.0, r / half_min);
}

float umbriel_smooth_corner_extent(float r, float half_min) { return min(r * UMBRIEL_SMOOTH_CORNER_EXTENT, half_min); }

// Signed distance to a rounded rectangle centered on the origin, negative inside.
float umbriel_rounded_rect_distance(vec2 p, vec2 half_size, float r) {
  float half_min = min(half_size.x, half_size.y);
  float cr = min(r, half_min);
  vec2 q = abs(p) - half_size + cr;
  float circular = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - cr;
  float circle = umbriel_corner_circle_weight(r, half_min);
  if (circle >= 1.0) {
    return circular;
  }

  // Gradient-normalized L4 superellipse: curvature stays continuous where the straight edges meet the corner.
  float extent = umbriel_smooth_corner_extent(r, half_min);
  vec2 qs = abs(p) - half_size + extent;
  vec2 m = max(qs, 0.0);
  float scale = max(m.x, m.y);
  float smooth_dist = min(max(qs.x, qs.y), 0.0) - extent;
  if (scale > 0.0) {
    vec2 u = m / scale;
    vec2 u2 = u * u;
    vec2 u4 = u2 * u2;
    float s2 = sqrt(u4.x + u4.y);
    float s4 = sqrt(s2);
    smooth_dist = (scale * s4 - extent) * (s2 * s4) / sqrt(u4.x * u2.x + u4.y * u2.y);
  }
  return mix(smooth_dist, circular, circle);
}
