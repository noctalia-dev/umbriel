#!/usr/bin/env bash
# Before/after material comparison; run from the repo inside nix develop.
set -euo pipefail
out=${1:-/tmp/umbriel-glass-bevel}
bin=${GLASS_TEST_BIN:-build-debug/umbrielfx/umbrielfx-glass-test}
before_shader=${GLASS_BEFORE_SHADER:-tests/fixtures/glass/initial-prototype.glsl}
before_padding=${GLASS_BEFORE_PADDING:-16}
after_shader=${GLASS_AFTER_SHADER:-examples/effects/backdrop/glass/shader.glsl}
mkdir -p "$out"
printf 'shader,width,height,scale,transform,pattern,median_ms,p95_ms,scratch_bytes,cache_bytes\n' > "$out/frames.csv"
: > "$out/gpu.log"
: > "$out/verification.csv"
: > "$out/verification.log"
for size in '640 400' '960 600' '1440 900'; do
  read -r width height <<< "$size"
  for pattern in 0 1 2 3; do
    for kind in before rounded; do
      if [[ $kind == before ]]; then
        shader=$before_shader
        padding=$before_padding
      else
        shader=$after_shader
        padding=32
      fi
      UMBRIEL_GLASS_OUTPUT=1920x1080 UMBRIEL_GLASS_INPUT=1 UMBRIEL_GLASS_PADDING=$padding \
        "$bin" "$shader" "$width" "$height" 1 0 "$pattern" "$out/$kind-$width-$pattern.ppm" 100 \
        >> "$out/frames.csv" 2>> "$out/gpu.log"
    done
  done
done
for pattern in 2 3; do
  for scale in 1 1.25 1.5; do
    for transform in 0 1 2 3 4 5 6 7; do
      UMBRIEL_GLASS_INPUT=1 UMBRIEL_GLASS_VERIFY=1 "$bin" "$after_shader" \
        321 211 "$scale" "$transform" "$pattern" "$out/verify-$pattern-$scale-$transform.ppm" 32 \
        >> "$out/verification.csv" 2>> "$out/verification.log"
    done
  done
done
# Include scene around the window to make the bending at its boundary visible.
for pattern in 0 1 2 3; do
  magick montage "$out/before-640-$pattern.ppm" "$out/rounded-640-$pattern.ppm" \
    -crop 704x464+96+96 +repage -tile 2x1 -geometry +6+6 "$out/comparison-$pattern.png"
done
sha256sum "$before_shader" "$after_shader" > "$out/shader-sha256.txt"
