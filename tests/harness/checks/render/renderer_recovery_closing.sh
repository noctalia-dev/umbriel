#!/usr/bin/env bash
# The renderer can be lost while a window closes, a reflow waits for its clients, and a scratchpad fades or sits hidden.
# While animation time stands still no tick moves any of them, so each has to come back drawn through the new renderer
# as it stood, and finish once time moves again. Client pixels are lost with the renderer until the client draws again,
# so the shaders here paint their own.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat > "$UMBRIEL_RUNTIME_DIR/green.glsl" <<'GLSL'
vec4 animation(vec2 uv) { return vec4(0.0, 1.0, 0.0, 1.0); }
GLSL
cat > "$UMBRIEL_RUNTIME_DIR/blue.glsl" <<'GLSL'
vec4 animation(vec2 uv) { return vec4(0.0, 0.0, 1.0, 1.0); }
GLSL
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[colors]
backdrop = "#000000FF"
[colors.border]
focused = "#FF00FFFF"
unfocused = "#FF00FFFF"
[appearance]
border_width = 8
outer_border_width = 0
corner_radius = 0
[appearance.shadow]
enabled = false
[layout]
mode = "dwindle"
gap = 0
[animation]
curve = "linear"
[animation.windows_in]
enabled = false
[animation.windows_out]
duration_ms = 1000
curve = "linear"
effect = "green"
[animation.windows_move]
duration_ms = 400
curve = "linear"
[animation.windows_resize]
duration_ms = 400
curve = "linear"
[animation.border]
enabled = false
[animation.scratchpad]
duration_ms = 1000
curve = "linear"
dim = 0.8
effect = "blue"
[effects.preset.green]
kind = "animation"
shader = "green.glsl"
[effects.preset.blue]
kind = "animation"
shader = "blue.glsl"
[[window_rule]]
match.title = "^float-"
default_floating = true
default_floating_size_px = { width = 400, height = 240 }
default_position = { x = 100, y = 100, anchor = "top_left" }
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" clock-freeze

readonly GREEN='g > 0.9 && r < 0.1 && b < 0.1' BLUE='b > 0.9 && r < 0.1 && g < 0.1' BORDER='r > 0.9 && b > 0.9 && g < 0.1'
readonly NOTHING='0 0 0 0'
losses=0
bounds() {
  grim "$UMBRIEL_RUNTIME_DIR/frame.png"
  "$UMBRIEL_PIXEL_PROBE" "$UMBRIEL_RUNTIME_DIR/frame.png" bbox "$1"
}

expect() { # $1 what is on screen, $2 its colour, $3 the box it covers
  local drawn
  drawn=$(bounds "$2")
  [[ $drawn == "$3" ]] || { echo "$1 covered '$drawn', expected '$3'"; exit 1; }
}
lose_renderer() {
  "$UMBRIEL" renderer-recover > /dev/null
  losses=$((losses + 1))
  await_lines "$UMBRIEL_LOG" '.*renderer recreated' "$losses" 0.02
}

id_of() { window_by_title "$1" | jq -r .id; }
open() {
  FILL_COLOR=0xFFFF0000 LOG_CONFIGURES=1 "$UMBRIEL_UNMAP_CLIENT" "$1" 400 240 > "$UMBRIEL_RUNTIME_DIR/$1.log" 2>&1 &
  await_window "$1"
  "$UMBRIEL" clock-advance 1500
}
close() {
  "$UMBRIEL" msg window-close "$(id_of "$1")" > /dev/null
  await_lines "$UMBRIEL_RUNTIME_DIR/$1.log" 'unmapped$' 1
}

# A close snapshot in the middle of its shader. Its box includes the border and its smoothing.
open float-closing
close float-closing
"$UMBRIEL" clock-advance 300
expect "the closing window" "$GREEN" '91 91 418 258'
lose_renderer
expect "the closing window after the loss" "$GREEN" '91 91 418 258'
"$UMBRIEL" clock-advance 1500
expect "the closed window" "$GREEN" "$NOTHING"

# A tiled close whose reflow waits for the survivor to redraw: a held snapshot stands in for the survivor, its border
# still around the old tile, while the closing window fades beside it.
mkfifo "$UMBRIEL_RUNTIME_DIR/survivor"
exec {survivor}<> "$UMBRIEL_RUNTIME_DIR/survivor"
RESIZE_FILL_COLOR=0xFFFF0000 RESIZE_ON_STDIN=1 "$UMBRIEL_UNMAP_CLIENT" survivor 1280 720 <&"$survivor" \
  > "$UMBRIEL_RUNTIME_DIR/survivor.log" 2>&1 &
await_window survivor
"$UMBRIEL" clock-advance 1500
open tile-closing
await_lines "$UMBRIEL_RUNTIME_DIR/survivor.log" 'resize-pending 624x704' 1
echo r >&"$survivor"
await_lines "$UMBRIEL_RUNTIME_DIR/survivor.log" 'resized 624x704' 1
"$UMBRIEL" clock-advance 1500
close tile-closing
await_lines "$UMBRIEL_RUNTIME_DIR/survivor.log" 'resize-pending 1264x704' 1
"$UMBRIEL" clock-advance 100
expect "the held survivor" "$BORDER" '0 0 640 720'
expect "the closing tile" "$GREEN" '640 0 640 720'
lose_renderer
expect "the held survivor after the loss" "$BORDER" '0 0 640 720'
expect "the closing tile after the loss" "$GREEN" '640 0 640 720'
echo r >&"$survivor"
await_lines "$UMBRIEL_RUNTIME_DIR/survivor.log" 'resized 1264x704' 1
"$UMBRIEL" clock-advance 1500
expect "the closed tile" "$GREEN" "$NOTHING"
expect "the survivor" "$BORDER" '0 0 1280 720'
close survivor
"$UMBRIEL" clock-advance 1500

# A scratchpad in the middle of its fade: the shader runs over its backdrop, which spans the output, and its window.
open float-pad
"$UMBRIEL" msg window-move-to-scratchpad > /dev/null
"$UMBRIEL" clock-advance 1500
"$UMBRIEL" msg scratchpad-toggle > /dev/null
"$UMBRIEL" clock-advance 300
expect "the fading scratchpad" "$BLUE" '0 0 1280 720'
lose_renderer
expect "the fading scratchpad after the loss" "$BLUE" '0 0 1280 720'
"$UMBRIEL" clock-advance 1500
expect "the shown scratchpad" "$BORDER" '92 92 416 256'

# A hidden scratchpad, on its output and then without one: still hidden after the loss, and whole when it shows again.
"$UMBRIEL" msg scratchpad-toggle > /dev/null
"$UMBRIEL" clock-advance 1500
for parked in "on its output" "without an output"; do
  if [[ $parked == without* ]]; then
    "$UMBRIEL" output-destroy HEADLESS-1 > /dev/null
    lose_renderer
    "$UMBRIEL" output-create HEADLESS-1 > /dev/null
  else
    lose_renderer
  fi
  expect "the scratchpad hidden $parked" "$BORDER" "$NOTHING"
  "$UMBRIEL" msg scratchpad-toggle > /dev/null
  "$UMBRIEL" clock-advance 300
  expect "the scratchpad shown again after hiding $parked" "$BLUE" '0 0 1280 720'
  "$UMBRIEL" clock-advance 1500
  expect "the scratchpad window after hiding $parked" "$BORDER" '92 92 416 256'
  "$UMBRIEL" msg scratchpad-toggle > /dev/null
  "$UMBRIEL" clock-advance 1500
done
"$UMBRIEL" settle > /dev/null
echo "closing windows, a held reflow and scratchpads came through $losses renderer losses in frozen time"
