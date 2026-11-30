// The C uploader arranges B slices in rows of 8. Each slice has an RGB8
// tile for the high bytes and an adjacent tile for the low bytes.
vec3 sample_icc_slice(sampler2D table, float dim, vec2 rg, float b) {
  const float columns = 8.0;
  vec2 atlas_size = dim * vec2(2.0 * columns, ceil(dim / columns));
  vec2 tile = dim * vec2(2.0 * mod(b, columns), floor(b / columns));
  vec2 texel = tile + rg + vec2(0.5);
  vec3 high = texture2D(table, texel / atlas_size).rgb;
  vec3 low = texture2D(table, (texel + vec2(dim, 0.0)) / atlas_size).rgb;
  // Reconstruction is linear, so bilinear filtering of the separate bytes
  // gives the same value as filtering the reconstructed RGB16 samples.
  return (high * 256.0 + low) / 257.0;
}

vec3 sample_icc_lut(sampler2D table, float dim, vec3 rgb) {
  vec3 position = clamp(rgb, vec3(0.0), vec3(1.0)) * (dim - 1.0);
  float lower = floor(position.b);
  float upper = min(lower + 1.0, dim - 1.0);
  return mix(
      sample_icc_slice(table, dim, position.rg, lower), sample_icc_slice(table, dim, position.rg, upper),
      position.b - lower
  );
}
