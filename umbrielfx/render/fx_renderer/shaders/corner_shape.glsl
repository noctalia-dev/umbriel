// Corner curve shared by every rounded shader, effect programs included, so every name carries the umbriel_ prefix.
// UMBRIEL_SMOOTH_CORNER_EXTENT is defined by the C side (corner_shape.h).

uniform int umbriel_corner_shape;

// Circular mode (1) or full-radius corners (including odd-sized integer floor(min(w, h) / 2)) stay true circular arcs
// so circles and pills remain circles; all smaller radii in smooth mode (0) use the G2 superellipse with no blend.
bool umbriel_corner_is_circle(float r, float half_min) {
  return umbriel_corner_shape != 0 || half_min <= 0.0 || (r + 0.5) >= half_min;
}

float umbriel_smooth_corner_extent(float r, float half_min) { return min(r * UMBRIEL_SMOOTH_CORNER_EXTENT, half_min); }

// Signed distance to a rounded rectangle centered on the origin, negative inside.
float umbriel_rounded_rect_distance(vec2 p, vec2 half_size, float r) {
  float half_min = min(half_size.x, half_size.y);
  if (umbriel_corner_is_circle(r, half_min)) {
    float cr = min(r, half_min);
    vec2 q = abs(p) - half_size + cr;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - cr;
  }

  // Gradient-normalized L4 superellipse: curvature stays continuous where the straight edges meet the corner.
  float extent = umbriel_smooth_corner_extent(r, half_min);
  vec2 qs = abs(p) - half_size + extent;
  vec2 m = max(qs, 0.0);
  float scale = max(m.x, m.y);
  if (scale <= 0.0) {
    return min(max(qs.x, qs.y), 0.0) - extent;
  }
  vec2 u = m / scale;
  vec2 u2 = u * u;
  vec2 u4 = u2 * u2;
  float s2 = sqrt(u4.x + u4.y);
  float s4 = sqrt(s2);
  return (scale * s4 - extent) * (s2 * s4) / sqrt(u4.x * u2.x + u4.y * u2.y);
}
