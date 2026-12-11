// Adapted from Liquid Glass Studio by Charles Yin (36e8ef2).
// https://github.com/iyinchao/liquid-glass-studio
/*
MIT License

Copyright (c) 2024 Charles Yin

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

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

// Proposed native-blur input; all optical distances are logical pixels.
// Match corner_radius = 10 in the window rule. No time input: static glass sleeps.
vec4 backdrop(vec2 uv) {
  vec2 size = max(umbriel_size, vec2(1.0));
  vec2 p = (uv - 0.5) * size;
  vec2 halfSize = size * 0.5;
  float radius = min(10.0, min(halfSize.x, halfSize.y));
  vec2 q = abs(p) - halfSize + radius;
  vec2 outside = max(q, 0.0);
  float lengthOutside = length(outside);
  float distance = max(0.0, radius - lengthOutside - min(max(q.x, q.y), 0.0));
  float bevel = min(44.0, min(halfSize.x, halfSize.y) * 0.55);
  // Join the two edge profiles as one smooth height field. The previous
  // nearest-edge normal turned across a narrow diagonal band at each corner.
  // The product and its analytic gradient keep height and direction continuous
  // across the entire bevel while preserving the profile along straight edges.
  vec2 edge = clamp((halfSize - abs(p)) / max(1.0, bevel), 0.0, 1.0);
  vec2 profile = edge * edge * (3.0 - 2.0 * edge);
  vec2 slope = 6.0 * edge * (1.0 - edge);
  vec2 gradient = slope * profile.yx;
  vec2 normal = gradient / max(length(gradient), 0.0001) * sign(p);
  float t = profile.x * profile.y;
  // A rounded optical profile: grazing at the outside, flat at the body.
  // Smooth both ends so the displacement does not kink at the bevel/body join.
  float sinIncident = 1.0 - t;
  float cosIncident = sqrt(max(0.0, 1.0 - sinIncident * sinIncident));
  float sinTransmitted = sinIncident / 1.45;
  float cosTransmitted = sqrt(1.0 - sinTransmitted * sinTransmitted);
  float bend = (sinIncident * cosTransmitted - cosIncident * sinTransmitted)
      / max(0.0001, cosIncident * cosTransmitted + sinIncident * sinTransmitted);
  // Stylized optical thickness, not the geometric corner radius. The bounded
  // ~27px displacement fits inside the preset's 32px sampling margin.
  float displacement = 120.0 * cosIncident * bend;
  vec2 refracted = uv + normal * displacement / size;
  // Frost the bent image across the entire bevel. Mixing raw scene pixels at
  // the outside made sharp background boundaries look like an unblurred strip.
  vec4 material = umbriel_sample_blurred(refracted);
  vec3 rgb = material.rgb / max(material.a, 0.0001);
  float luma = dot(rgb, vec3(0.2126, 0.7152, 0.0722));
  rgb = mix(mix(rgb, vec3(luma), 0.12), vec3(0.18, 0.19, 0.22), 0.18);
  float facing = dot(normalize(vec2(-0.62, -0.78)), normal);
  float fresnel = pow(clamp(1.0 - distance / 7.0, 0.0, 1.0), 5.0);
  float glare = pow(abs(facing), 2.8) * mix(0.62, 1.0, step(0.0, facing));
  rgb = mix(rgb, vec3(0.94, 0.97, 1.0), fresnel * (0.12 + 0.32 * glare));
  return vec4(clamp(rgb, 0.0, 1.0) * material.a, material.a);
}
