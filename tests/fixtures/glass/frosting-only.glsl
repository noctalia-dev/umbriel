// Benchmark control: the glass rendering path without optical styling.
// Preserve premultiplied alpha. Input kernel, padding and attached title bar
// match the glass case; this is not a replacement blur algorithm.
vec4 backdrop(vec2 uv) { return umbriel_sample_blurred(uv); }
