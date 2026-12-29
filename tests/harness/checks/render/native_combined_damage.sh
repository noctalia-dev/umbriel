#!/usr/bin/env bash
# Combined native blur: damage, output transforms and client-request fallback.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
cat >> "$UMBRIEL_CONFIG" <<'EOF'
[animation]
enabled = false
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 16
[appearance.shadow]
enabled = false
[appearance.title_bar]
mode = "forced"
height = 40
[appearance.blur]
enabled = true
optimized = false
include_title_bar = true
radius = 5
passes = 3
noise = 0.0
brightness = 1.0
contrast = 1.0
saturation = 1.0
[colors.title_bar]
background = "#0000000D"
background_unfocused = "#0000000D"
[[window_rule]]
match.title = "^combined-"
blur = true
blur_ignore_alpha = 0.01
default_floating = true
default_position = { x = 80, y = 120, anchor = "top_left" }
[output.HEADLESS-1]
scale = 1.0
transform = "normal"
EOF
reload() { "$UMBRIEL" msg config-reload > /dev/null; "$UMBRIEL" settle > /dev/null; }
capture() { "$UMBRIEL" settle > /dev/null; grim -o HEADLESS-1 "$1"; }
reload
mkfifo "$UMBRIEL_RUNTIME_DIR/background.fifo"
exec {background_fd}<>"$UMBRIEL_RUNTIME_DIR/background.fifo"
LAYER_CONTROL=1 "$UMBRIEL_LAYER_CLIENT" HEADLESS-1 0 bottom-layer <"$UMBRIEL_RUNTIME_DIR/background.fifo" \
  >"$UMBRIEL_RUNTIME_DIR/background.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/background.log" ready 1
FILL_COLOR=0x0D000000 FOLLOW_CONFIGURES=1 "$UMBRIEL_UNMAP_CLIENT" combined-damage 320 240 \
  >"$UMBRIEL_RUNTIME_DIR/client.log" 2>&1 &
client_pid=$!
await_lines "$UMBRIEL_RUNTIME_DIR/client.log" mapped 1
id=$("$UMBRIEL" windows --json | jq -r '.[] | select(.title == "combined-damage") | .id')
incremental="$UMBRIEL_RUNTIME_DIR/incremental.png"
full="$UMBRIEL_RUNTIME_DIR/full.png"
compare() {
  local state=$1 largest differing
  capture "$incremental"
  # The existing harness control forces full damage even when already off.
  "$UMBRIEL" blur-composite-split off > /dev/null
  capture "$full"
  read -r largest differing < <("$UMBRIEL_PIXEL_PROBE" "$incremental" diff "$full")
  ((largest <= 1)) || { echo "$state: incremental/full differ by $largest in $differing pixels"; exit 1; }
}
transforms=(normal 90 180 270)
if [[ ${NATIVE_COMBINED_FLIPPED:-0} == 1 ]]; then
  transforms=(flipped flipped-90 flipped-180 flipped-270)
fi
for scale in 1.0 1.25; do
  for transform in "${transforms[@]}"; do
    sed -i -e "s/^scale = .*/scale = $scale/" -e "s/^transform = .*/transform = \"$transform\"/" "$UMBRIEL_CONFIG"
    reload
    "$UMBRIEL" msg window-move-to top_left 96 128 --window "$id" > /dev/null
    compare "move $scale $transform"
    "$UMBRIEL" msg window-modify-width-right 0.01 > /dev/null
    compare "resize $scale $transform"
    tag="$scale-$transform"
    echo "color $tag FF4488CC" >&"$background_fd"
    await_lines "$UMBRIEL_RUNTIME_DIR/background.log" "done $tag" 1
    compare "backdrop $scale $transform"
    "$UMBRIEL" msg window-modify-width-right -0.01 > /dev/null
    "$UMBRIEL" msg window-move-to top_left 80 120 --window "$id" > /dev/null
    echo "color reset-$tag FF5577AA" >&"$background_fd"
    await_lines "$UMBRIEL_RUNTIME_DIR/background.log" "done reset-$tag" 1
  done
done
kill "$client_pid"
wait "$client_pid" || true
sed -i -e 's/^scale = .*/scale = 1.25/' -e 's/^transform = .*/transform = "normal"/' "$UMBRIEL_CONFIG"
reload
mkfifo "$UMBRIEL_RUNTIME_DIR/request.fifo"
exec {request_fd}<>"$UMBRIEL_RUNTIME_DIR/request.fifo"
FILL_COLOR=0x0D000000 "$UMBRIEL_BACKGROUND_EFFECT_CLIENT" combined-request 320 240 \
  <"$UMBRIEL_RUNTIME_DIR/request.fifo" >"$UMBRIEL_RUNTIME_DIR/request.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/request.log" mapped 1
# Partial and explicitly empty client requests keep the existing separate path.
for region in '0 0 160 240' '0 0 0 0'; do
  echo "r $region" >&"$request_fd"
  await_lines "$UMBRIEL_RUNTIME_DIR/request.log" "region $region" 1
  capture "$incremental"
  sed -i 's/^include_title_bar = true$/include_title_bar = false/' "$UMBRIEL_CONFIG"
  reload
  capture "$full"
  read -r largest differing < <("$UMBRIEL_PIXEL_PROBE" "$incremental" diff "$full")
  ((largest <= 1)) || { echo "client-request fallback differs: $largest in $differing pixels"; exit 1; }
  sed -i 's/^include_title_bar = false$/include_title_bar = true/' "$UMBRIEL_CONFIG"
  reload
done
"$UMBRIEL" effect-frames --json | jq -e '[.outputs[].eligible] | add == 0' > /dev/null
echo 'combined native damage matches full repaint across scales/transforms; client requests retain existing behavior'
