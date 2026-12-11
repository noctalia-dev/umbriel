#!/usr/bin/env bash
# Run from the repository root, inside nix develop. Requires a DRM render node.
set -euo pipefail
out=${1:-/tmp/umbriel-glass-comparison}
bin=${GLASS_TEST_BIN:-build-debug/umbrielfx/umbrielfx-glass-test}
mkdir -p "$out"
for log in gpu.log gaussian.log verification.log verification.csv; do
  : > "$out/$log"
done
printf 'shader,width,height,scale,transform,pattern,median_ms,p95_ms,scratch_bytes,cache_bytes\n' > "$out/frames.csv"
for size in '640 400' '960 600' '1440 900'; do
  read -r width height <<< "$size"
  for pattern in 0 1 2; do
    for kind in native original glass; do
      case $kind in
        native) shader=-; input=() ;;
        original) shader=tests/fixtures/glass/lysec-original.glsl; input=() ;;
        glass) shader=examples/effects/backdrop/glass/shader.glsl; input=(UMBRIEL_GLASS_INPUT=1) ;;
      esac
      env UMBRIEL_GLASS_OUTPUT=1920x1080 "${input[@]}" "$bin" "$shader" "$width" "$height" 1 0 "$pattern" \
        "$out/$kind-$width-$pattern.ppm" 100 >> "$out/frames.csv" 2>> "$out/gpu.log"
    done
    UMBRIEL_GLASS_OUTPUT=1920x1080 UMBRIEL_GLASS_INPUT=1 UMBRIEL_GLASS_GAUSSIAN=1 "$bin" examples/effects/backdrop/glass/shader.glsl \
      "$width" "$height" 1 0 "$pattern" "$out/gaussian-source-$width-$pattern.ppm" 1 \
      > /dev/null 2>> "$out/gaussian.log"
  done
done
for scale in 1 1.25 1.5; do
  for transform in 0 1 2 3 4 5 6 7; do
    UMBRIEL_GLASS_INPUT=1 UMBRIEL_GLASS_VERIFY=1 "$bin" examples/effects/backdrop/glass/shader.glsl \
      321 211 "$scale" "$transform" 2 "$out/verify-$scale-$transform.ppm" 32 \
      >> "$out/verification.csv" 2>> "$out/verification.log"
  done
done
