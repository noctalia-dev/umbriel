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

// Frosted optical glass, tuned for a dark translucent window.
// Dimensions are logical pixels. Match kCornerRadius to appearance.corner_radius.
const float kCornerRadius = 36.0;
const float kBevelWidth = 44.0;
const float kRefraction = 0.68;
const float kRimBlur = 12.0;
const float kRimOpacity = 0.62;
const float kBodyBlur = 72.0;
const float kTint = 0.23;
const float kDither = 2.0 / 255.0;
const float kFresnel = 0.25;
const float kGlare = 0.74;

vec4 glassSample(vec2 uv, vec2 pixel) {
    return umbriel_sample(clamp(uv, 0.5 * pixel, vec2(1.0) - 0.5 * pixel));
}

vec3 colorOf(vec4 rgba) {
    return rgba.rgb / max(rgba.a, 0.0001);
}

// Interleaved gradient noise in physical-pixel coordinates. A stationary
// pattern avoids both the structured blur contours and temporal flicker.
float glassNoise(vec2 p) {
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

// Studio uses a separable Gaussian blur. Our single-pass approximation
// rotates and stratifies the disk per pixel to suppress coherent contours.
vec4 glassDiffuse(vec2 uv, vec2 pixel, float radius, vec2 pixelCoord) {
    float phase = 6.28318530718 * glassNoise(pixelCoord);
    float c = cos(phase);
    float s = sin(phase);
    mat2 rotation = mat2(c, s, -s, c);
    float radialJitter = glassNoise(pixelCoord.yx + vec2(37.0, 113.0));
    vec4 sum = vec4(0.0);
    float total = 0.0;
    for (int i = 0; i < 80; ++i) {
        float t = (float(i) + 0.5) / 80.0;
        float a = 2.39996323 * float(i) + 0.43;
        float r = sqrt((float(i) + radialJitter) / 80.0);
        vec2 offset = rotation * (r * vec2(cos(a), sin(a)));
        float weight = exp(-3.0 * t);
        sum += glassSample(uv + offset * pixel * radius, pixel) * weight;
        total += weight;
    }
    return sum / total;
}

// The small optical rim is a second layer. Its tighter kernel is only
// evaluated inside the bevel, and never replaces the soft body wholesale.
vec4 glassRim(vec2 uv, vec2 pixel, float radius, vec2 pixelCoord) {
    float phase = 6.28318530718 * glassNoise(pixelCoord);
    float jitter = glassNoise(pixelCoord.yx + vec2(37.0, 113.0));
    vec4 sum = vec4(0.0);
    float total = 0.0;
    for (int i = 0; i < 24; ++i) {
        float t = (float(i) + 0.5) / 24.0;
        float a = 2.39996323 * float(i) + phase;
        vec2 offset = sqrt((float(i) + jitter) / 24.0) * vec2(cos(a), sin(a));
        float weight = exp(-3.0 * t);
        sum += glassSample(uv + radius * pixel * offset, pixel) * weight;
        total += weight;
    }
    return sum / total;
}

// Opposing glare lobes are independent of the optical displacement.
// As in Studio, increasing hardness narrows a power-shaped edge envelope.
float edgeEnvelope(float dist, float width, float hardness) {
    return pow(clamp(1.0 - dist / width + hardness, 0.0, 1.0), 5.0);
}

vec4 backdrop(vec2 uv) {
    vec2 size = max(umbriel_size, vec2(1.0));
    vec2 pixel = 1.0 / size;
    vec2 halfSize = 0.5 * size;
    vec2 pixelCoord = floor(uv * size * max(umbriel_scale, 0.001));
    float shortSide = min(halfSize.x, halfSize.y);
    vec2 p = (uv - 0.5) * size;
    float radius = min(kCornerRadius, max(0.0, shortSide - 1.0));
    vec2 q = abs(p) - (halfSize - radius);
    vec2 outside = max(q, vec2(0.0));
    float outsideLength = length(outside);
    float d = max(0.0, radius - outsideLength - min(max(q.x, q.y), 0.0));
    vec2 normal = outsideLength > 0.0001
        ? outside / outsideLength
        : (q.x > q.y ? vec2(1.0, 0.0) : vec2(0.0, 1.0));
    normal *= sign(p);

    // Preserve a single, evenly frosted body. Superimpose a narrow,
    // gently refracted optical rim with a continuous opacity transition.
    float bevel = max(1.0, min(kBevelWidth, shortSide * 0.55));
    float bodyRadius = max(1.0, min(kBodyBlur, shortSide * 0.7));
    vec4 diffuse = glassDiffuse(uv, pixel, bodyRadius, pixelCoord);
    if (d < bevel) {
        float lens = 1.0 - smoothstep(0.0, bevel, d);
        float shift = d * clamp(kRefraction, 0.0, 0.95) * lens;
        vec2 refracted = uv + normal * pixel * shift;
        vec4 rim = glassRim(refracted, pixel, min(kRimBlur, bodyRadius), pixelCoord);
        float weight = kRimOpacity * (1.0 - smoothstep(0.08 * bevel, bevel, d));
        diffuse = mix(diffuse, rim, weight);
    }
    vec3 rgb = colorOf(diffuse);

    // Dark regular glass: compress contrast while retaining scene colors.
    float luma = dot(rgb, vec3(0.2126, 0.7152, 0.0722));
    vec3 subdued = mix(rgb, vec3(luma), 0.12);
    subdued *= 1.0 - 0.16 * smoothstep(0.18, 0.82, luma);
    rgb = mix(subdued, vec3(0.18, 0.19, 0.22), kTint);

    // Studio-inspired Fresnel envelope and two opposite glints. Add the
    // reflections after tinting so even dark glass has a visible surface.
    vec2 light = normalize(vec2(-0.62, -0.78));
    float facing = dot(light, normal);
    float lobe = pow(abs(facing), 2.8) * mix(0.62, 1.0, step(0.0, facing));
    float fresnel = edgeEnvelope(d, 10.0, 0.04);
    float glare = edgeEnvelope(d, 6.5, 0.06) * lobe;
    vec3 highlight = mix(vec3(0.92, 0.95, 1.0), vec3(1.0), luma);
    float shoulder = 0.07 * exp(-d / 5.5)
        * (abs(facing) * 0.65 + 0.35) * (1.0 - smoothstep(0.5 * bevel, bevel, d));
    rgb = mix(rgb, highlight, clamp(kFresnel * fresnel + kGlare * glare + shoulder, 0.0, 0.95));

    // A darker outline on the sides between the two glints increases
    // separation over bright wallpaper without outlining the whole surface.
    float darkRim = (1.0 - smoothstep(0.5, 2.0, d)) * (1.0 - abs(facing));
    rgb *= 1.0 - darkRim * mix(0.08, 0.34, luma);

    // Triangular, zero-mean color dither before framebuffer quantization.
    // This only affects the backdrop, not the client composited above it.
    float noise = glassNoise(pixelCoord + vec2(17.0, 47.0))
        + glassNoise(pixelCoord.yx + vec2(83.0, 29.0)) - 1.0;
    rgb += vec3(noise * kDither);

    return vec4(clamp(rgb, 0.0, 1.0) * diffuse.a, diffuse.a);
}
