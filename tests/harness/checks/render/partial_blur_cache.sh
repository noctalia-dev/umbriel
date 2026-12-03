#!/usr/bin/env bash
# Compare every output pixel after incremental updates with a forced full rebuild.
set -euo pipefail
source "$UMBRIEL_REPO/tests/harness/checks/render/optimized_blur_idle.sh"
layer_command margins partial-origin 0 0 0 0
layer_command child-move partial-child 301 203
"$UMBRIEL" clock-freeze
compare_cache() {
  local label=$1 largest differing
  grim "$UMBRIEL_RUNTIME_DIR/partial.png"
  "$UMBRIEL" blur-cache-refresh --json > "$UMBRIEL_RUNTIME_DIR/cache-refresh.json"
  grim "$UMBRIEL_RUNTIME_DIR/full.png"
  read -r largest differing < <("$UMBRIEL_PIXEL_PROBE" "$UMBRIEL_RUNTIME_DIR/partial.png" diff "$UMBRIEL_RUNTIME_DIR/full.png")
  ((largest <= 1)) || { echo "$label: partial/full mismatch $largest in $differing pixels"; exit 1; }
}
compare_cache prime
for radius in 1 4 9; do
  sed -i "s/^radius = .*/radius = $radius/" "$UMBRIEL_CONFIG"
  "$UMBRIEL" msg config-reload > /dev/null
  "$UMBRIEL" clock-advance 5000
  compare_cache "radius-$radius-config"
  for i in $(seq 1 6); do
    if ((i % 2)); then color=FFFF0000; else color=FF0000FF; fi
    layer_command child-color "partial-$radius-$i" "$color"
    compare_cache "radius-$radius-update-$i"
  done
done
# Unknown geometry invalidates the whole cache, including both old and new locations.
layer_command child-move partial-move 895 565
compare_cache moved
layer_command child-color partial-edge FF00FFFF
compare_cache edge
jq -e '.partial_updates > 0' "$UMBRIEL_RUNTIME_DIR/cache-refresh.json" > /dev/null
# Fractional output scale must retain the conservative full rebuild fallback.
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[output."HEADLESS-1"]
scale = 1.25
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" clock-advance 5000
compare_cache fractional-prime
before=$(jq '.partial_updates' "$UMBRIEL_RUNTIME_DIR/cache-refresh.json")
layer_command child-color fractional-update FFFF00FF
compare_cache fractional-update
after=$(jq '.partial_updates' "$UMBRIEL_RUNTIME_DIR/cache-refresh.json")
((before == after)) || { echo 'fractional scale did not use the full rebuild fallback'; exit 1; }
echo 'partial blur updates match forced full rebuilds, including halos, odd positions, radii and movement'
