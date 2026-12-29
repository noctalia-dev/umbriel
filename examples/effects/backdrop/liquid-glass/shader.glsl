// Lens, flared edges and rim adapted from blur2.frag by trivisa-itihasa, patches 0001-0004.
// https://github.com/trivisa-itihasa/umbriel-glass/tree/7d3983f82752e84a9e8e2fc8819dd49712f90acd
/*
Copyright (c) 2017, 2018 Drew DeVault
Copyright (c) 2014 Jari Vetoniemi

Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in
the Software without restriction, including without limitation the rights to
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
of the Software, and to permit persons to whom the Software is furnished to do
so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/

uniform vec4 umbriel_corner_radius;
uniform vec4 umbriel_glass[3]; // refraction/bezel/dispersion/highlight, outline, tint
uniform vec4 umbriel_region_area[8];
uniform vec4 umbriel_region_box[8];
uniform vec4 umbriel_region_radii[8];
uniform vec4 umbriel_region_edges[8];

#define GLASS_INDEX 1.5 // refractive index

struct Glass {
  vec2 normal;   // outward refraction direction
  float slope;   // nearest edge's bezel profile
  float overlap; // residual profile at the center
  float dist;    // signed outline distance, negative inside
};

vec2 glass_contour(vec2 inset, float corner, float limit, float bezel, out float depth) {
  // At depth d, move the arc center inward by (limit - corner) * t * (2 - t), t = d / limit.
  // This widens small corners even when the bezel fills the window. The center comes to rest
  // at the short axis, so the arc always fits and pill contours stay concentric.
  depth = min(inset.x, inset.y);
  float travel = limit - corner;
  float t = max(depth, 0.0) / limit;
  float center = corner + travel * t * (2.0 - t);
  if (max(inset.x, inset.y) < center) {
    // Solve length(center(d) - inset) = center(d) - d with Newton steps on the arc only.
    for (int i = 0; i < 3; ++i) {
      vec2 v = max(center - inset, vec2(0.0));
      float reach = max(length(v), 0.001);
      float speed = 2.0 * travel * (1.0 - t) / limit;
      float derivative = 1.0 + speed * ((v.x + v.y) / reach - 1.0);
      depth = max(0.0, depth - (reach - center + depth) / max(derivative, 1.0));
      t = depth / limit;
      center = corner + travel * t * (2.0 - t);
    }
  }

  // Turn the ray across both sides of the arc tangencies. Restricting the turn to
  // the arc itself concentrates the distortion in a triangle on wide bezels.
  // For remaining half-size h and arc radius r, f = 1 - r/h. The band width
  // h * (1 - f^4) approaches 4r for small corners and never crosses the short axis.
  float f = (travel / limit) * (1.0 - t);
  float width = max((center - depth) * (1.0 + f) * (1.0 + f * f), 0.001);
  float u = clamp(0.5 + 0.5 * (inset.x - inset.y) / width, 0.0, 1.0);
  // Quintic interpolation brings both angular velocity and acceleration to zero.
  float angle = 1.57079633 * u * u * u * (10.0 + u * (6.0 * u - 15.0));
  vec2 n = vec2(cos(angle), sin(angle));
  // Pill contours and the innermost overlapping contours turn radially.
  // This lets the displacement pass smoothly through the center of a square.
  float radial_weight = smoothstep(0.5 * limit, limit, corner);
  if (limit < bezel) {
    radial_weight = max(radial_weight, smoothstep(max(0.5, limit / bezel), 1.0, t));
  }
  if (radial_weight > 0.0) {
    vec2 radial = max(center - inset, vec2(0.0));
    radial /= max(length(radial), 0.001);
    n = mix(n, radial, radial_weight);
    n /= max(length(n), 0.001);
  }
  return n;
}

Glass glass_surface(vec2 pos, vec4 glass_body, vec4 radii, vec4 edges, float bezel) {
  // Move joined edges beyond the lens. Flares are measured from the original box.
  vec4 extend = min(edges, vec4(1.0)) * (max(bezel, min(glass_body.z, glass_body.w)) + 1.0);
  vec4 glass_box = vec4(glass_body.xy - extend.zx, glass_body.zw + extend.zx + extend.wy);
  vec4 glass_radii = max(radii, vec4(0.0));
  vec3 glass_flare = vec3(0.0);
  if (edges.x > 1.0) {
    glass_flare = vec3(-radii.xy, 1.0);
  }
  if (edges.y > 1.0) {
    glass_flare = vec3(-radii.zw, 2.0);
  }
  if (edges.z > 1.0) {
    glass_flare = vec3(-radii.xz, 3.0);
  }
  if (edges.w > 1.0) {
    glass_flare = vec3(-radii.yw, 4.0);
  }
  Glass glass;
  vec2 half_size = glass_box.zw * 0.5;
  vec2 p = pos - glass_box.xy - half_size;
  vec2 row = p.y < 0.0 ? glass_radii.xy : glass_radii.zw;
  float limit = min(half_size.x, half_size.y);
  glass.overlap = max(1.0 - limit / bezel, 0.0);
  float corner = min(p.x < 0.0 ? row.x : row.y, limit);
  vec2 inset = half_size - abs(p);
  vec2 turn = vec2(1.0, 0.0);

  if (glass_flare.z > 0.0) {
    // Bend the side into the flare before solving the contour so the opposite
    // edge still contributes. At the tangent the inset and rotation are unchanged.
    vec2 near = pos - glass_body.xy;
    vec2 far = glass_body.zw - near;
    bool horizontal = glass_flare.z < 2.5;
    bool leading = glass_flare.z == 1.0 || glass_flare.z == 3.0;
    float along = horizontal ? near.x : near.y;
    float opposite = horizontal ? far.x : far.y;
    float up = horizontal ? (leading ? near.y : far.y) : (leading ? near.x : far.x);
    bool first = along < opposite;
    float flare = first ? glass_flare.x : glass_flare.y;
    float side = min(along, opposite);
    float span = min(min(bezel, limit), (horizontal ? glass_body.w : glass_body.z) - up);
    if (up < flare && side < span) {
      vec2 v = vec2(side + flare, up - flare);
      float reach = max(length(v), 0.001);
      float weight = 1.0 - smoothstep(0.0, span, side);
      inset += (horizontal ? vec2(1.0, 0.0) : vec2(0.0, 1.0)) * (reach - flare - side) * weight;
      // Mirror the rotation for the other end, the trailing edge and vertical bars.
      if ((first == leading) != horizontal) {
        v.y = -v.y;
      }
      turn = normalize(mix(turn, v / reach, weight));
    }
  }
  vec2 q = corner - inset;
  glass.dist = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - corner;
  float depth;
  vec2 n = glass_contour(inset, corner, limit, bezel, depth) * sign(p);
  glass.normal = mat2(turn.x, turn.y, -turn.y, turn.x) * n;
  glass.slope = clamp(1.0 - depth / bezel, glass.overlap, 1.0);
  return glass;
}

// Displacement and glow as fractions of their edge values. The bezel's cross section
// is the squircle height = (1 - s^4)^(1/4), which flattens into the interior.
vec2 glass_profile(float s) {
  float s3 = s * s * s;
  // The surface rises by s3 over a run of `run`; at the edge it is vertical.
  float run = pow(max(1.0 - s3 * s, 0.0), 0.75);
  vec2 incident = vec2(s3, run) / length(vec2(s3, run)); // sine, cosine
  float sine = incident.x / GLASS_INDEX;
  float cosine = sqrt(1.0 - sine * sine);
  float bend = (incident.x * cosine - incident.y * sine) / (incident.y * cosine + incident.x * sine);
  return vec2(bend / sqrt(GLASS_INDEX * GLASS_INDEX - 1.0), s3);
}

vec2 glass_response(Glass glass) {
  vec2 response = glass_profile(glass.slope);
  // Reflect the profile across the center. Subtract after refraction: tapering
  // the input instead cubes the falloff and leaves a flat strip between bezels.
  float opposite = 2.0 * glass.overlap - glass.slope;
  if (opposite > 0.0) {
    response -= glass_profile(opposite);
    // If the opposite bezel reaches this edge, restore full strength there.
    float at_edge = 2.0 * glass.overlap - 1.0;
    if (at_edge > 0.0) {
      response /= 1.0 - glass_profile(at_edge);
    }
  }
  return response;
}

vec4 backdrop(vec2 uv) {
  vec4 lens = umbriel_glass[0];
  vec4 tint = umbriel_glass[2];
  vec2 pos = uv * umbriel_size;
  vec4 body = vec4(0.0, 0.0, umbriel_size);
  vec4 radii = umbriel_corner_radius.xywz;
  vec4 edges = vec4(0.0);
  if (umbriel_region_area[0].z != 0.0) {
    body = vec4(0.0);
    for (int i = 0; i < 8; ++i) {
      vec4 area = umbriel_region_area[i];
      vec2 delta = pos - area.xy;
      if (all(greaterThanEqual(delta, vec2(0.0))) && all(lessThan(delta, area.zw))) {
        body = umbriel_region_box[i];
        radii = umbriel_region_radii[i];
        edges = umbriel_region_edges[i];
        break;
      }
    }
  }
  if (body.z <= 0.0 || lens.y <= 0.0) {
    vec4 flatColor = umbriel_sample_blurred(uv);
    return vec4(mix(flatColor.rgb, tint.rgb * flatColor.a, tint.a), flatColor.a);
  }

  Glass glass = glass_surface(pos, body, radii, edges, lens.y);
  vec2 response = glass_response(glass);
  vec2 shift = -glass.normal * lens.x * response.x / umbriel_size;
  vec4 color = umbriel_sample_blurred(uv + shift);
  if (response.x > 0.0 && lens.z > 0.0) {
    vec4 red = umbriel_sample_blurred(uv + shift * (1.0 - lens.z));
    vec4 blue = umbriel_sample_blurred(uv + shift * (1.0 + lens.z));
    color.r = red.r * color.a / max(red.a, 0.0001);
    color.b = blue.b * color.a / max(blue.a, 0.0001);
  }
  float rim = smoothstep(-1.5, 0.0, glass.dist);
  float facing = dot(glass.normal, vec2(-0.6, -0.8));
  float lit = facing * facing * (facing > 0.0 ? 1.0 : 0.5);
  float glow = response.y * max(facing, 0.0);
  float light = lens.w * clamp(rim * (0.2 + 0.8 * lit) + 0.2 * glow, 0.0, 1.0);
  color.rgb = mix(color.rgb, tint.rgb * color.a, tint.a);
  color.rgb = mix(color.rgb, vec3(color.a), light);
  float line = smoothstep(-0.5, 0.5, glass.dist + 1.0);
  color.rgb = mix(color.rgb, vec3(0.7 * color.a), line * umbriel_glass[1].x);
  return color;
}
