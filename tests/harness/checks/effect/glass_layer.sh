#!/usr/bin/env bash
# Two translucent notification cards on one layer each get an independent lens.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cp "$UMBRIEL_REPO/examples/effects/backdrop/liquid-glass/shader.glsl" "$UMBRIEL_RUNTIME_DIR/lens.glsl"
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[animation]
enabled = false
[colors]
backdrop = "#000000FF"
[effects]
in_capture = true
[effects.preset.lens]
kind = "backdrop"
shader = "lens.glsl"
[effects.preset.lens.glass]
highlight = 0.0
outline = 1.0
tint = "#FF0000FF"
[[layer_rule]]
match.namespace = "^umbriel-output-restore-regression$"
match.layer = "overlay"
backdrop_effect = "lens"
corner_radius = 20
blur_optimized = false
CONFIG
reload() {
  "$UMBRIEL" msg config-reload > /dev/null
  "$UMBRIEL" settle > /dev/null
}
reload
log="$UMBRIEL_RUNTIME_DIR/layer.log"
mkfifo "$UMBRIEL_RUNTIME_DIR/control"
exec {fd}<>"$UMBRIEL_RUNTIME_DIR/control"
LAYER_CONTROL=1 "$UMBRIEL_LAYER_CLIENT" HEADLESS-1 0 overlay-layer <&"$fd" > "$log" 2>&1 &
await_events "$log" ready 1 "the layer"
send() {
  printf '%s\n' "$*" >&"$fd"
  await_events "$log" "done $2" 1 "$2"
}
image="$UMBRIEL_RUNTIME_DIR/layer.png"
capture() {
  "$UMBRIEL" settle > /dev/null
  grim -o HEADLESS-1 "$image"
}
pixel() {
  local r g b
  read -r r g b < <("$UMBRIEL_PIXEL_PROBE" "$image" pixel "$1" "$2")
  echo "$1,$2 expected $3, got $r $g $b"
  case "$3" in
    red) ((r > 200 && g < 10 && b < 10)) ;;
    green) ((r < 10 && g > 200 && b < 10)) ;;
    rim) ((r > 130 && g > 130 && b > 130)) ;;
    black) ((r < 10 && g < 10 && b < 10)) ;;
  esac
}
send color translucent 08000000
capture
pixel 100 100 red
pixel 1 1 black
send blur cards 20 20 160 60 20 120 160 60
capture
pixel 100 20 rim
pixel 100 50 red
pixel 100 100 black
pixel 100 120 rim
pixel 100 150 red
pixel 100 180 black
"$UMBRIEL" renderer-recover > /dev/null
await_lines "$UMBRIEL_LOG" ".*renderer recreated" 1
capture
pixel 100 120 rim
pixel 100 150 red
sed -i 's/FF0000FF/00FF00FF/;s/outline = 1.0/outline = 0.0/' "$UMBRIEL_CONFIG"
reload
capture
pixel 100 20 green
pixel 100 150 green
"$UMBRIEL" effect-frames --json | jq -e '[.outputs[].eligible] | add == 0' > /dev/null
send blur empty
capture
pixel 100 50 black
send blur restored 20 20 160 60
capture
pixel 100 50 green
# A sharp change 15 pixels below the card edge comes into view only through the lens.
mkfifo "$UMBRIEL_RUNTIME_DIR/behind"
exec {behind}<>"$UMBRIEL_RUNTIME_DIR/behind"
LAYER_CONTROL=1 "$UMBRIEL_LAYER_CLIENT" HEADLESS-1 0 bottom-layer <&"$behind" > "$log.behind" 2>&1 &
await_events "$log.behind" ready 1 "the backdrop"
printf 'margins stripe 35 0 0 0\n' >&"$behind"
await_events "$log.behind" "done stripe" 1 "the green stripe"
sed -i 's/00FF00FF/00000000/; /highlight =/a refraction = 0' "$UMBRIEL_CONFIG"
reload
capture
pixel 100 20 black
pixel 100 50 green
sed -i 's/refraction = 0/refraction = 24/' "$UMBRIEL_CONFIG"
reload
capture
pixel 100 20 green
printf 'color changed FFFF0000\n' >&"$behind"
await_events "$log.behind" "done changed" 1 "the red stripe"
capture
pixel 100 20 red

# On a card shorter than one bezel, the edge still reaches the stripe at y=35
# while the opposing bezels nearly cancel just above the center.
send blur narrow 20 27 160 8
capture
pixel 100 27 red
pixel 100 30 black
send blur wide 20 20 160 60

# Only the tail pass reads time. Disabling the rule releases its frame request.
echo 'vec4 backdrop(vec2 uv) { return vec4(0.0, 1.0, 0.1 * abs(sin(umbriel_time)), 1.0); }' > "$UMBRIEL_RUNTIME_DIR/tail.glsl"
sed -i 's/^shader = "lens.glsl"/passes = [{shader = "lens.glsl"}, {shader = "tail.glsl"}]/' "$UMBRIEL_CONFIG"
reload
"$UMBRIEL" effect-frames --json | jq -e '.outputs[0].eligible == 1' > /dev/null
capture
read -r r g b < <("$UMBRIEL_PIXEL_PROBE" "$image" pixel 100 50)
((g > 200 && r < 10))
send blur paused
capture
"$UMBRIEL" effect-frames --json | jq -e '.outputs[0].eligible == 0' > /dev/null
send blur resumed 20 20 160 60
capture
"$UMBRIEL" effect-frames --json | jq -e '.outputs[0].eligible == 1' > /dev/null
sed -i 's/backdrop_effect = "lens"/backdrop_effect = "off"/' "$UMBRIEL_CONFIG"
reload
capture
pixel 100 50 red
"$UMBRIEL" effect-frames --json | jq -e '.outputs[0].eligible == 0' > /dev/null
