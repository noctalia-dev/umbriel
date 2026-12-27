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

#define GLASS_CORNER_GROWTH 0.5
#define GLASS_INDEX 1.5 // refractive index

struct Glass {
  vec2 normal; // outward at the nearest edge
  float slope; // 1 at the edge, 0 on the flat interior
  float dist;  // signed, negative inside
};

Glass glass_surface(vec2 pos, vec4 glass_body, vec4 radii, vec4 edges, float bezel) {
  // Move joined edges beyond the lens. Flares are measured from the original box.
  vec4 extend = min(edges, vec4(1.0)) * (min(glass_body.z, glass_body.w) + 1.0);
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
  float corner = min(p.x < 0.0 ? row.x : row.y, min(half_size.x, half_size.y));
  vec2 q = abs(p) - half_size + corner;
  glass.dist = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - corner;

  // The contour at depth d is the outline inset by d. It has the window's own corner at the edge, and its corner radius
  // grows by `grow` per pixel of depth, so no crease forms where the edges meet. Large corners limit the growth, down
  // to the concentric contours of a pill.
  float grow = clamp((min(half_size.x, half_size.y) - corner) / bezel - 1.0, -1.0, GLASS_CORNER_GROWTH);
  float move = 1.0 + grow;
  vec2 inset = half_size - abs(p);
  float depth = min(inset.x, inset.y);
  vec2 n = inset.x < inset.y ? vec2(1.0, 0.0) : vec2(0.0, 1.0);
  if (max(inset.x, inset.y) < corner + move * max(depth, 0.0)) {
    // On the arc: length(move * d + v) = corner + grow * d.
    vec2 v = corner - inset;
    float a = 2.0 * move * move - grow * grow;
    float b = move * (v.x + v.y) - grow * corner;
    float c = dot(v, v) - corner * corner;
    float root = sqrt(max(b * b - a * c, 0.0));
    if (abs(a) < 0.00001) {
      depth = abs(b) > 0.00001 ? -c / (2.0 * b) : depth;
    } else {
      depth = b > 0.0 ? -c / (b + root) : (root - b) / a;
    }
    n = move * depth + v;
    n /= max(length(n), 0.001);
  }
  // Blend from the outline into the growing arc.
  depth = mix(-glass.dist, depth, smoothstep(0.0, max(corner, 1.0), depth));
  glass.normal = n * sign(p);
  glass.slope = 1.0 - clamp(depth / bezel, 0.0, 1.0);

  if (glass_flare.z > 0.0) {
    // Beside the flared edge the outline is an arc centered outside the body.
    vec2 near = pos - glass_body.xy;
    vec2 far = glass_body.zw - near;
    bool horizontal = glass_flare.z < 2.5;
    bool leading = glass_flare.z == 1.0 || glass_flare.z == 3.0;
    float along = horizontal ? near.x : near.y;
    float opposite = horizontal ? far.x : far.y;
    float up = horizontal ? (leading ? near.y : far.y) : (leading ? near.x : far.x);
    bool first = along < opposite;
    float flare = first ? glass_flare.x : glass_flare.y;
    float inset = min(along, opposite);
    if (up < flare && inset < bezel) {
      vec2 v = vec2(inset + flare, up - flare);
      float reach = max(length(v), 0.001);
      vec2 n = -v / reach;
      n = vec2(first ? n.x : -n.x, leading ? n.y : -n.y);
      glass.normal = horizontal ? n : n.yx;
      glass.slope = 1.0 - clamp((reach - flare) / bezel, 0.0, 1.0);
      glass.dist = flare - reach;
    }
  }
  return glass;
}

// How far the glass displaces a ray from straight above, as a fraction of the displacement at the edge. The bezel's
// cross section is the squircle height = (1 - s^4)^(1/4), which flattens into the interior without a visible seam.
float glass_displacement(float s) {
  float s3 = s * s * s;
  // The surface rises by s3 over a run of `run`; at the edge it is vertical.
  float run = pow(max(1.0 - s3 * s, 0.0), 0.75);
  vec2 incident = vec2(s3, run) / length(vec2(s3, run)); // sine, cosine
  float sine = incident.x / GLASS_INDEX;
  float cosine = sqrt(1.0 - sine * sine);
  float bend = (incident.x * cosine - incident.y * sine) / (incident.y * cosine + incident.x * sine);
  return bend / sqrt(GLASS_INDEX * GLASS_INDEX - 1.0);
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

  float bezel = min(lens.y, min(body.z, body.w) * 0.5);
  Glass glass = glass_surface(pos, body, radii, edges, bezel);
  float curve = glass_displacement(glass.slope);
  vec2 shift = -glass.normal * (lens.x * bezel / lens.y) * curve / umbriel_size;
  vec4 color = umbriel_sample_blurred(uv + shift);
  if (curve > 0.0 && lens.z > 0.0) {
    vec4 red = umbriel_sample_blurred(uv + shift * (1.0 - lens.z));
    vec4 blue = umbriel_sample_blurred(uv + shift * (1.0 + lens.z));
    color.r = red.r * color.a / max(red.a, 0.0001);
    color.b = blue.b * color.a / max(blue.a, 0.0001);
  }
  float rim = smoothstep(-1.5, 0.0, glass.dist);
  float facing = dot(glass.normal, vec2(-0.6, -0.8));
  float lit = facing * facing * (facing > 0.0 ? 1.0 : 0.5);
  float glow = glass.slope * glass.slope * glass.slope * max(facing, 0.0);
  float light = lens.w * clamp(rim * (0.2 + 0.8 * lit) + 0.2 * glow, 0.0, 1.0);
  color.rgb = mix(color.rgb, tint.rgb * color.a, tint.a);
  color.rgb = mix(color.rgb, vec3(color.a), light);
  float line = smoothstep(-0.5, 0.5, glass.dist + 1.0);
  color.rgb = mix(color.rgb, vec3(0.7 * color.a), line * umbriel_glass[1].x);
  return color;
}
