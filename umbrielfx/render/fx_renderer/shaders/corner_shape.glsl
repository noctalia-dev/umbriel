// Corner curve shared by every rounded shader, effect programs included, so every name carries the umbriel_ prefix.
// UMBRIEL_SMOOTH_CORNER_EXTENT is defined by the C side (corner_shape.h).

// 0 draws smooth corners, 1 plain circular arcs.
uniform int umbriel_corner_shape;

// Smooth corners transition from an L4 superellipse (p = 4) to a circular arc (p = 2) as r grows from a quarter to
// half of the shorter side, preserving G2 continuity for every p > 2 while keeping circles and pills circular.
// Pinned by umbrielfx/tests/effects.c (corner-shape).
float umbriel_corner_circle_weight(float r, float half_min) {
  return umbriel_corner_shape == 1 || half_min <= 0.0 ? 1.0 : smoothstep(0.5, 1.0, (r + 0.5) / half_min);
}

float umbriel_corner_exponent(float circle) { return mix(4.0, 2.0, circle); }

float umbriel_smooth_corner_extent(float r, float half_min, float circle) {
  if (circle <= 0.0) {
    return min(r * UMBRIEL_SMOOTH_CORNER_EXTENT, half_min);
  }
  float p = umbriel_corner_exponent(circle);
  // Diagonal-matching extent: (1 - 2^(-1/2)) / (1 - 2^(-1/p)), matching UMBRIEL_SMOOTH_CORNER_EXTENT at p = 4 and 1 at
  // p = 2.
  float factor = 0.29289322 / (1.0 - pow(2.0, -1.0 / p));
  return min(r * factor, half_min);
}

// Signed distance to a rounded rectangle centered on the origin, negative inside.
float umbriel_rounded_rect_distance(vec2 p, vec2 half_size, float r) {
  float half_min = min(half_size.x, half_size.y);
  float circle = umbriel_corner_circle_weight(r, half_min);
  if (circle >= 1.0) {
    float cr = min(r, half_min);
    vec2 q = abs(p) - half_size + cr;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - cr;
  }

  // Gradient-normalized Lp superellipse: curvature stays continuous where the straight edges meet the corner.
  float extent = umbriel_smooth_corner_extent(r, half_min, circle);
  vec2 qs = abs(p) - half_size + extent;
  vec2 m = max(qs, 0.0);
  float scale = max(m.x, m.y);
  if (scale <= 0.0) {
    return min(max(qs.x, qs.y), 0.0) - extent;
  }
  vec2 u = m / scale;
  if (circle <= 0.0) {
    vec2 u2 = u * u;
    vec2 u4 = u2 * u2;
    float s2 = sqrt(u4.x + u4.y);
    float s4 = sqrt(s2);
    return (scale * s4 - extent) * (s2 * s4) / sqrt(u4.x * u2.x + u4.y * u2.y);
  }
  float exp_p = umbriel_corner_exponent(circle);
  float gx = u.x > 0.0 ? pow(u.x, exp_p - 1.0) : 0.0;
  float gy = u.y > 0.0 ? pow(u.y, exp_p - 1.0) : 0.0;
  float sp = gx * u.x + gy * u.y;
  float s = pow(sp, 1.0 / exp_p);
  return (scale * s - extent) * (sp / s) / sqrt(gx * gx + gy * gy);
}
