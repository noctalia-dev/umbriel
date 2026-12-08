#!/usr/bin/env bash
# An output region source copies only its logical rectangle, at the output's
# buffer scale, draws an outline just outside it while the session runs and
# removes it after, clips a rectangle that overhangs the output, and stops a
# session whose rectangle misses the output entirely.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
capture_config
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[output.HEADLESS-1]
mode = "1280x720"
scale = 2
[[window_rule]]
match.title = "^left$"
default_floating = true
default_floating_size_px = { width = 100, height = 100 }
default_position = { x = 100, y = 100, anchor = "top_left" }
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle > /dev/null

FOLLOW_CONFIGURES=1 FILL_COLOR=0xFF00FF00 "$UMBRIEL_UNMAP_CLIENT" left 200 200 \
  > "$UMBRIEL_RUNTIME_DIR/left.log" 2>&1 &
await_window left
"$UMBRIEL" settle > /dev/null

# Logical (50,50) 200x200 is buffer (100,100) 400x400. Buffer point (200,200)
# is logical (150,150), inside the window; (20,20) is logical (60,60), outside.
readonly INSIDE_LOG="$UMBRIEL_RUNTIME_DIR/region-inside.log"
CAPTURE_PROBES="200 200 20 20" "$UMBRIEL_CAPTURE_CLIENT" --output HEADLESS-1 --region 50,50,200,200 \
  > "$INSIDE_LOG" 2>&1 &
await_lines "$INSIDE_LOG" 'probe HEADLESS-1 .* x=20 ' 1
grep -q '^constraints HEADLESS-1 400 400$' "$INSIDE_LOG" || { echo "wrong region size: $(tr '\n' '|' < "$INSIDE_LOG")"; exit 1; }
grep -q 'x=200 y=200 rgb=00ff00$' "$INSIDE_LOG" || { echo "window missing from region: $(tr '\n' '|' < "$INSIDE_LOG")"; exit 1; }
if grep -q 'x=20 y=20 rgb=00ff00$' "$INSIDE_LOG"; then
  echo "region offset wrong: window pixels at its top-left corner"
  exit 1
fi

# A 2 px outline around 200x200 logical pixels, at scale 2.
readonly FULL_IMAGE="$UMBRIEL_RUNTIME_DIR/region-full.png"
outline_pixels() {
  grim "$FULL_IMAGE"
  "$UMBRIEL_PIXEL_PROBE" "$FULL_IMAGE" count 'r>0.2&&r<0.3&&g>0.7&&g<0.8&&b>0.3&&b<0.4'
}
frame=$(outline_pixels)
[[ $frame == 6464 ]] || { echo "unexpected region outline: $frame pixels"; exit 1; }

# Logical (600,300) 100x100 overhangs the 640x360 output: 40x60 remain, 80x120 in buffer pixels.
readonly EDGE_LOG="$UMBRIEL_RUNTIME_DIR/region-edge.log"
"$UMBRIEL_CAPTURE_CLIENT" --output HEADLESS-1 --region 600,300,100,100 > "$EDGE_LOG" 2>&1 &
await_lines "$EDGE_LOG" 'frame ' 1
grep -q '^constraints HEADLESS-1 80 120$' "$EDGE_LOG" || { echo "region not clipped: $(tr '\n' '|' < "$EDGE_LOG")"; exit 1; }

readonly OFF_LOG="$UMBRIEL_RUNTIME_DIR/region-off.log"
"$UMBRIEL_CAPTURE_CLIENT" --output HEADLESS-1 --region 700,0,50,50 > "$OFF_LOG" 2>&1 &
await_lines "$OFF_LOG" 'session-stopped' 1

# Ending every session removes the outlines.
kill $(jobs -p) 2> /dev/null || true
wait 2> /dev/null || true
"$UMBRIEL" settle > /dev/null
frame=$(outline_pixels)
[[ $frame == 0 ]] || { echo "outline left after the sessions ended: $frame pixels"; exit 1; }
