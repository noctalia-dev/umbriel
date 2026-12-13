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

# On a rotated output at a fractional scale, the crop meets the outline on the same pixel edge, so no edge of the
# frame carries outline pixels. Each case gives the region, its frame size, and a probe at the middle of each edge.
region_edges_clean() {
  local transform=$1 scale=$2 region=$3 size=$4 probes=$5
  sed -i -e '/^\[output.HEADLESS-1\]$/,/^\[\[/{' -e '/^transform = /d' -e 's/^mode = .*/mode = "640x360"/' \
    -e "s/^scale = .*/scale = $scale\ntransform = \"$transform\"/" -e '}' "$UMBRIEL_CONFIG"
  "$UMBRIEL" msg config-reload > /dev/null
  "$UMBRIEL" settle > /dev/null
  local log="$UMBRIEL_RUNTIME_DIR/region-$transform.log"
  CAPTURE_PROBES="$probes" "$UMBRIEL_CAPTURE_CLIENT" --output HEADLESS-1 --region "$region" > "$log" 2>&1 &
  local client=$!
  await_lines "$log" 'probe HEADLESS-1 ' 4
  kill "$client" 2> /dev/null || true
  wait "$client" 2> /dev/null || true
  grep -q "^constraints HEADLESS-1 $size\$" "$log" || { echo "$transform: wrong region size: $(tr '\n' '|' < "$log")"; exit 1; }
  if grep -q '^probe HEADLESS-1 .*rgb=40c057$' "$log"; then
    echo "$transform at scale $scale: outline inside the region: $(grep '^probe' "$log" | tr '\n' '|')"
    exit 1
  fi
}
# Logical (50,50) 160x176 at 1.25 is 200x220 with every edge on a half pixel.
region_edges_clean 180 1.25 50,50,160,176 "200 220" "0 110 199 110 100 0 100 219"
# Logical (50,50) 101x151 at 1.5 is 152x227 in the output's orientation, 227x152 in its buffer.
region_edges_clean 90 1.5 50,50,101,151 "227 152" "0 76 226 76 113 0 113 151"
