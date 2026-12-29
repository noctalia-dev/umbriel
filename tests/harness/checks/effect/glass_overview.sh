#!/usr/bin/env bash
# Shared glass follows the inset content radius on overview cards.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
cat > "$UMBRIEL_RUNTIME_DIR/white.glsl" <<'GLSL'
vec4 backdrop(vec2 uv) { return uv.y < 40.0 / 340.0 ? vec4(1) : vec4(0, 0, 1, 1); }
GLSL
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[animation]
enabled = false
[appearance]
border_width = 12
outer_border_width = 0
corner_radius = 40
[appearance.shadow]
enabled = false
[appearance.title_bar]
mode = "forced"
height = 40
[colors.title_bar]
background = "#0000000D"
background_unfocused = "#0000000D"
[colors.overview]
background_tint = "#000000FF"
workspace_background = "#000000FF"
[overview]
zoom = 0.5
background_blur = false
[effects]
in_capture = true
[effects.preset.white]
kind = "backdrop"
shader = "white.glsl"
[effects.preset.white.backdrop_input]
include_title_bar = true
[[window_rule]]
match.title = "^glass-overview$"
backdrop_effect = "white"
blur_ignore_alpha = 0.01
default_floating = true
default_position = { x = 100, y = 160, anchor = "top_left" }
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
FILL_COLOR=0x0D000000 "$UMBRIEL_UNMAP_CLIENT" glass-overview 400 300 > "$UMBRIEL_RUNTIME_DIR/client.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/client.log" mapped 1
for zoom in 0.5 0.75; do
  sed -i "s/^zoom = .*/zoom = $zoom/" "$UMBRIEL_CONFIG"
  "$UMBRIEL" msg config-reload > /dev/null
  "$UMBRIEL" msg overview-open > /dev/null
  "$UMBRIEL" settle > /dev/null
  image="$UMBRIEL_RUNTIME_DIR/overview.png"
  grim -o HEADLESS-1 "$image"
  read -r x y w h < <("$UMBRIEL_PIXEL_PROBE" "$image" bbox 'r < 0.02 && g < 0.02 && b > 0.9')
  ((w > 0 && h > 0))
  read -r px py < <(awk -v x="$x" -v y="$y" -v z="$zoom" 'BEGIN {printf "%d %d\n", x+10*z, y-30*z}')
  read -r r g b < <("$UMBRIEL_PIXEL_PROBE" "$image" pixel "$px" "$py")
  ((r > 200 && g > 200 && b > 200)) || { echo "overview glass corner at zoom $zoom: $r,$g,$b"; exit 1; }
  "$UMBRIEL" msg overview-close > /dev/null
done

# A runtime selection made while the overview is open reaches a card laid out without a backdrop.
id=$("$UMBRIEL" windows --json | jq -r '.[] | select(.title == "glass-overview").id')
"$UMBRIEL" msg effect-backdrop-set off --window "$id" > /dev/null
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle > /dev/null
"$UMBRIEL" msg effect-backdrop-set white --window "$id" > /dev/null
"$UMBRIEL" settle > /dev/null
grim -o HEADLESS-1 "$image"
read -r _ _ w h < <("$UMBRIEL_PIXEL_PROBE" "$image" bbox 'r < 0.02 && g < 0.02 && b > 0.9')
((w > 0 && h > 0)) || { echo "runtime backdrop did not reach the open overview card"; exit 1; }
