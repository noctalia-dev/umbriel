#!/usr/bin/env bash
# Foot-like low-alpha client: the real demonstration shader survives the 0.01 mask threshold.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../../.." && pwd)
cp "$repo/examples/effects/backdrop/glass/shader.glsl" "$UMBRIEL_RUNTIME_DIR/glass.glsl"
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[animation]
enabled = false
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 10
[appearance.shadow]
enabled = false
[appearance.blur]
enabled = false
[colors]
backdrop = "#2288CCFF"
[effects]
in_capture = true
[effects.preset.glass]
kind = "backdrop"
shader = "glass.glsl"
[effects.preset.glass.backdrop_input]
blur_radius = 5
blur_passes = 3
padding = 32
[[window_rule]]
match.title = "^glass-low-alpha$"
default_floating = true
backdrop_effect = "glass"
blur_ignore_alpha = 0.01
default_position = { x = 100, y = 100, anchor = "top_left" }
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
FILL_COLOR=0x0D000000 "$UMBRIEL_UNMAP_CLIENT" glass-low-alpha 400 300 > "$UMBRIEL_RUNTIME_DIR/client.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/client.log" mapped 1
"$UMBRIEL" settle > /dev/null
read -r x y < <("$UMBRIEL" windows --json | jq -r '.[] | select(.title == "glass-low-alpha") | "\(.x + .w/2) \(.y + .h/2)"')
grim "$UMBRIEL_RUNTIME_DIR/glass.png"
assert_region_rgb "$UMBRIEL_RUNTIME_DIR/glass.png" "3x3+$x+$y" 42 113 160 "glass under low-alpha client"
"$UMBRIEL" effect-frames --json | jq -e '[.outputs[].eligible] | add == 0' > /dev/null
sed -i 's/blur_ignore_alpha = 0.01/blur_ignore_alpha = 0.4/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle > /dev/null
grim "$UMBRIEL_RUNTIME_DIR/suppressed.png"
assert_region_rgb "$UMBRIEL_RUNTIME_DIR/suppressed.png" "3x3+$x+$y" 32 129 194 "default threshold suppresses glass"
echo "demonstration material, 0.05 client alpha, 0.01 threshold, and idle scheduling verified"
