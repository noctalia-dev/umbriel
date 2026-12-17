#!/usr/bin/env bash
# Independent window/overlay materials retain coverage and opacity when native
# blur is restricted by a client request or fades on focus changes.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
cat > "$UMBRIEL_RUNTIME_DIR/window.glsl" <<'GLSL'
vec4 window(vec2 uv) { return vec4(0.5, 0, 0, 1); }
GLSL
cat > "$UMBRIEL_RUNTIME_DIR/overlay.glsl" <<'GLSL'
vec4 window(vec2 uv) { return umbriel_sample(uv) + vec4(0, 0.5, 0, 0); }
GLSL
cat > "$UMBRIEL_RUNTIME_DIR/ring.glsl" <<'GLSL'
vec4 border(vec2 uv) { return vec4(0); }
GLSL
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[animation]
enabled = true
[animation.windows_in]
enabled = false
[animation.windows_out]
enabled = false
[animation.windows_move]
enabled = false
[animation.windows_opacity]
duration_ms = 1000
curve = "linear"
[animation.dim_unfocused]
enabled = false
[appearance]
border_width = 2
outer_border_width = 0
corner_radius = 0
[appearance.shadow]
enabled = false
[appearance.title_bar]
mode = "off"
[appearance.blur]
enabled = true
optimized = false
radius = 3
passes = 2
noise = 0.0
brightness = 1.0
contrast = 1.0
saturation = 1.0
[colors]
backdrop = "#0000FFFF"
[effects]
in_capture = true
border_unfocused = true
[effects.preset.window]
kind = "window"
shader = "window.glsl"
[effects.preset.overlay]
kind = "window"
shader = "overlay.glsl"
[effects.preset.ring]
kind = "border"
shader = "ring.glsl"
overlay = "overlay"
[[window_rule]]
match.title = "^material-policy$"
default_floating = true
default_position = { x = 100, y = 100, anchor = "top_left" }
window_effect = "window"
border_effect = "ring"
blur_ignore_alpha = 0.01
[[window_rule]]
match.title = "^material-policy$"
match.is_focused = true
blur = true
[[window_rule]]
match.title = "^material-helper$"
default_floating = true
default_position = { x = 700, y = 100, anchor = "top_left" }
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
mkfifo "$UMBRIEL_RUNTIME_DIR/request.fifo"
exec {request_fd}<>"$UMBRIEL_RUNTIME_DIR/request.fifo"
FILL_COLOR=0x0D000000 "$UMBRIEL_BACKGROUND_EFFECT_CLIENT" material-policy 400 300 \
  <&"$request_fd" > "$UMBRIEL_RUNTIME_DIR/request.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/request.log" mapped 1
"$UMBRIEL_UNMAP_CLIENT" material-helper 200 200 > "$UMBRIEL_RUNTIME_DIR/helper.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/helper.log" mapped 1
id=$("$UMBRIEL" windows --json | jq -r '.[] | select(.title == "material-policy") | .id')
helper=$("$UMBRIEL" windows --json | jq -r '.[] | select(.title == "material-helper") | .id')
"$UMBRIEL" msg window-focus "$id" > /dev/null
"$UMBRIEL" settle > /dev/null
"$UMBRIEL" clock-freeze > /dev/null
read -r x y w h < <("$UMBRIEL" windows --json | jq -r '.[] | select(.title == "material-policy") | "\(.x) \(.y) \(.w) \(.h)"')
failures=0
check_material() {
  local phase=$1 r g b dx
  grim -o HEADLESS-1 "$UMBRIEL_RUNTIME_DIR/material.png"
  for dx in "$((w/4))" "$((3*w/4))"; do
    read -r r g b < <("$UMBRIEL_PIXEL_PROBE" "$UMBRIEL_RUNTIME_DIR/material.png" pixel "$((x+dx))" "$((y+h/2))")
    # Both stages remain visible through the unchanged 5%-black client.
    if ((r < 117 || r > 125 || g < 117 || g > 125 || b > 5)); then
      echo "$phase at x=$dx: expected both material stages, got $r,$g,$b"
      failures=$((failures+1))
    fi
  done
}
for region in '0 0 400 300' '0 0 200 300' '0 0 0 0'; do
  echo "r $region" >&"$request_fd"
  await_lines "$UMBRIEL_RUNTIME_DIR/request.log" "region $region" 1
  "$UMBRIEL" clock-advance 1 > /dev/null
  check_material "request $region"
done
# Destroying the protocol object and committing restores rule-driven blur.
# A NULL region alone still overrides the rule with an empty request.
echo d >&"$request_fd"
await_lines "$UMBRIEL_RUNTIME_DIR/request.log" destroyed 1
echo p >&"$request_fd"
await_lines "$UMBRIEL_RUNTIME_DIR/request.log" committed 1
"$UMBRIEL" clock-advance 1000 > /dev/null
check_material 'before focus fade'
for target in "$helper" "$id"; do
  "$UMBRIEL" msg window-focus "$target" > /dev/null
  for step in 1 249 250 250 250; do
    "$UMBRIEL" clock-advance "$step" > /dev/null
    check_material "focus $target after $step ms"
  done
done
((failures == 0)) || { echo "$failures material coverage/opacity failures"; exit 1; }
echo 'window and overlay retain full coverage through partial/empty blur requests and both focus fades'
