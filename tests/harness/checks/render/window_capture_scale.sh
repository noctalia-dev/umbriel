#!/usr/bin/env bash
# harness: outputs=2
# A persistent window capture must renegotiate physical buffer sizes after both
# output scale changes and moves, while preserving native client pixel detail.
# A client-scoped capture-scale factor must not affect other captures.
# An unmapped auxiliary subsurface outside the window must never enlarge its capture.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly BASE_CONFIG="$UMBRIEL_RUNTIME_DIR/window-scale-base.toml"
readonly CLIENT_LOG="$UMBRIEL_RUNTIME_DIR/window-scale-client.log"
readonly CAPTURE_LOG="$UMBRIEL_RUNTIME_DIR/window-scale-capture.log"
readonly OTHER_LOG="$UMBRIEL_RUNTIME_DIR/window-scale-other.log"
readonly CAPTURE_FIFO="$UMBRIEL_RUNTIME_DIR/window-scale-capture.fifo"
readonly IMAGE="$UMBRIEL_RUNTIME_DIR/window-scale.png"
cp "$UMBRIEL_CONFIG" "$BASE_CONFIG"

configure() {
  cat "$BASE_CONFIG" > "$UMBRIEL_CONFIG"
  cat >> "$UMBRIEL_CONFIG" <<CONFIG
[animation]
enabled = false
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
[appearance.shadow]
enabled = false
[appearance.blur]
enabled = false
[output.HEADLESS-1]
mode = "3200x2000"
scale = $1
position = [0, 0]
[output.HEADLESS-2]
scale = 1.25
position = [3200, 0]
[[window_rule]]
match.title = "^window-capture-scale$"
default_output = "HEADLESS-1"
default_floating = true
default_floating_size_px = { width = 322, height = 202 }
default_position = { x = 100, y = 100, anchor = "top_left" }
CONFIG
  "$UMBRIEL" msg config-reload > /dev/null
  "$UMBRIEL" settle > /dev/null
}

configure 2.5
UNMAPPED_SUBSURFACE=1 "$UMBRIEL_FRACTIONAL_CLIENT" window-capture-scale 322 202 > "$CLIENT_LOG" 2>&1 &
client_pid=$!
trap 'kill -CONT "$client_pid" 2>/dev/null || true' EXIT
await_lines "$CLIENT_LOG" 'mapped .* scale 300/120' 1
"$UMBRIEL" settle > /dev/null
window=$("$UMBRIEL" windows --json | jq -ce '.[] | select(.title == "window-capture-scale")')
window_id=$(jq -r '.id' <<< "$window")
readonly WINDOW_LABEL="window:$window_id"

expect_capture() {
  local numerator=$1 denominator=$2 from_line=$3 description=$4 log=${5:-$CAPTURE_LOG}
  local dimensions width height expected_width expected_height
  dimensions=$("$UMBRIEL" windows --json | jq -r --arg id "$window_id" '.[] | select(.id == $id) | "\(.w) \(.h)"')
  read -r width height <<< "$dimensions"
  expected_width=$(((width * numerator + denominator - 1) / denominator))
  expected_height=$(((height * numerator + denominator - 1) / denominator))
  for _ in $(seq 100); do
    if tail -n +"$from_line" "$log" | awk -v label="$WINDOW_LABEL" -v w="$expected_width" -v h="$expected_height" '
      $1 == "constraints" && $2 == label && $3 == w && $4 == h { constraints = 1 }
      $1 == "frame" && $2 == label && $7 == w && $8 == h { frame = 1 }
      END { exit !(constraints && frame) }
    '; then
      break
    fi
    sleep 0.05
  done
  if ! tail -n +"$from_line" "$log" | awk -v label="$WINDOW_LABEL" -v w="$expected_width" -v h="$expected_height" '
    $1 == "constraints" && $2 == label && $3 == w && $4 == h { constraints = 1 }
    $1 == "frame" && $2 == label && $7 == w && $8 == h { frame = 1 }
    END { exit !(constraints && frame) }
  '; then
    echo "$description: no new constraints and delivered frame at ${expected_width}x${expected_height}"
    cat "$log"
    exit 1
  fi
}

grim -T "$window_id" "$IMAGE"
[[ $("$UMBRIEL_PIXEL_PROBE" "$IMAGE" size) == '805x505' ]] || {
  echo "initial fractional screenshot: expected 805x505, got $("$UMBRIEL_PIXEL_PROBE" "$IMAGE" size)"
  exit 1
}
# Native blue and green single-pixel columns must survive capture. Rendering at
# scale 1 and enlarging the result cannot produce this alternating pixel detail.
counts=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" count 'b>0.99&&g<0.01&&r<0.01' 'g>0.99&&b<0.01&&r<0.01' '120x1+100+100')
[[ $counts == '60 60' ]] || { echo "native capture columns were resampled: $counts"; exit 1; }
[[ $("$UMBRIEL_PIXEL_PROBE" "$IMAGE" pixel 100 100) != "$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" pixel 101 100)" ]] || {
  echo 'adjacent native capture columns lost their alternating detail'
  exit 1
}
[[ $("$UMBRIEL" windows --json | jq -r --arg id "$window_id" '.[] | select(.id == $id) | "\(.w) \(.h)"') == '322 202' ]]

mkfifo "$CAPTURE_FIFO"
CAPTURE_CONTROL=1 "$UMBRIEL_CAPTURE_CLIENT" --window "$window_id" --capture-scale 0.5 < "$CAPTURE_FIFO" > "$CAPTURE_LOG" 2>&1 &
capture_pid=$!
exec {CAPTURE_FD}> "$CAPTURE_FIFO"
expect_capture 5 4 1 'initial fractional capture scale'
"$UMBRIEL_CAPTURE_CLIENT" --window "$window_id" > "$OTHER_LOG" 2>&1 &
other_pid=$!
expect_capture 5 2 1 'independent fractional capture' "$OTHER_LOG"

scale_requests=0
set_capture_scale() {
  scale_requests=$((scale_requests + 1))
  printf 'scale %s\n' "$1" >&"$CAPTURE_FD"
  await_lines "$CAPTURE_LOG" 'scale-set' "$scale_requests"
}

from_line=$(($(wc -l < "$CAPTURE_LOG") + 1))
set_capture_scale 1
expect_capture 5 2 "$from_line" 'capture-scale factor on a live source'
grim -T "$window_id" "$IMAGE"
[[ $("$UMBRIEL_PIXEL_PROBE" "$IMAGE" size) == '805x505' ]] || {
  echo 'independent screenshot was downscaled'
  exit 1
}
from_line=$(($(wc -l < "$CAPTURE_LOG") + 1))
set_capture_scale 0.5
expect_capture 5 4 "$from_line" 'factor restored before output scale change'
from_line=$(($(wc -l < "$CAPTURE_LOG") + 1))
other_line=$(($(wc -l < "$OTHER_LOG") + 1))
configure 0.5
expect_capture 1 4 "$from_line" 'factor follows a sub-native output scale'
expect_capture 1 2 "$other_line" 'other client remains native' "$OTHER_LOG"
from_line=$(($(wc -l < "$CAPTURE_LOG") + 1))
set_capture_scale 1
expect_capture 1 2 "$from_line" 'factor 1 matches a sub-native output scale'
from_line=$(($(wc -l < "$CAPTURE_LOG") + 1))
configure 2.5
expect_capture 5 2 "$from_line" 'factor 1 follows restored output scale'
from_line=$(($(wc -l < "$CAPTURE_LOG") + 1))
set_capture_scale 0.5
expect_capture 5 4 "$from_line" 'factor restored before auto'
from_line=$(($(wc -l < "$CAPTURE_LOG") + 1))
set_capture_scale 0
expect_capture 5 2 "$from_line" 'capture-scale auto restoring the output scale'

from_line=$(($(wc -l < "$CAPTURE_LOG") + 1))
set_capture_scale 0.00390625
expect_capture 5 512 "$from_line" 'minimum representable capture factor'
from_line=$(($(wc -l < "$CAPTURE_LOG") + 1))
set_capture_scale 0
expect_capture 5 2 "$from_line" 'auto after the minimum factor'

from_line=$(($(wc -l < "$CAPTURE_LOG") + 1))
# Freeze this contained client so no new surface commit can hide a missing
# capture-source refresh. Capturing its last committed buffer must still work.
kill -STOP "$client_pid"
configure 1
expect_capture 1 1 "$from_line" 'live transition to scale 1'
kill -CONT "$client_pid"

from_line=$(($(wc -l < "$CAPTURE_LOG") + 1))
configure 2.5
expect_capture 5 2 "$from_line" 'live transition back to scale 2.5'

from_line=$(($(wc -l < "$CAPTURE_LOG") + 1))
"$UMBRIEL" msg window-focus "$window_id" > /dev/null
"$UMBRIEL" msg window-move-to-workspace --index 1 --output HEADLESS-2 > /dev/null
"$UMBRIEL" settle > /dev/null
expect_capture 5 4 "$from_line" 'move to a scale 1.25 output with pixel rounding'

from_line=$(($(wc -l < "$CAPTURE_LOG") + 1))
set_capture_scale 0.5
expect_capture 5 8 "$from_line" 'factor on the scale 1.25 output'
from_line=$(($(wc -l < "$CAPTURE_LOG") + 1))
"$UMBRIEL" msg window-move-to-workspace --index 1 --output HEADLESS-1 > /dev/null
"$UMBRIEL" settle > /dev/null
expect_capture 5 4 "$from_line" 'factor follows move back to scale 2.5'

from_line=$(($(wc -l < "$CAPTURE_LOG") + 1))
set_capture_scale 0
expect_capture 5 2 "$from_line" 'zero restores output scale'

from_line=$(($(wc -l < "$CAPTURE_LOG") + 1))
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
"$UMBRIEL" settle > /dev/null
expect_capture 5 2 "$from_line" 'fullscreen capture'
from_line=$(($(wc -l < "$CAPTURE_LOG") + 1))
set_capture_scale 0.5
expect_capture 5 4 "$from_line" 'fullscreen factor before client disconnect'
from_line=$(($(wc -l < "$CAPTURE_LOG") + 1))
printf 'destroy-scale\n' >&"$CAPTURE_FD"
await_lines "$CAPTURE_LOG" 'scale-destroyed' 1
expect_capture 5 2 "$from_line" 'destroying the controller restores output scale'
printf 'release\n' >&"$CAPTURE_FD"
await_lines "$CAPTURE_LOG" 'capture-released' 1
from_line=$(($(wc -l < "$CAPTURE_LOG") + 1))
printf 'resume\n' >&"$CAPTURE_FD"
expect_capture 5 2 "$from_line" 'new capture after destroying the controller'
exec {CAPTURE_FD}>&-
kill -TERM "$capture_pid"
wait "$capture_pid" || true
kill -TERM "$other_pid"
wait "$other_pid" || true
"$UMBRIEL" settle > /dev/null
grim -T "$window_id" "$IMAGE"
[[ $("$UMBRIEL_PIXEL_PROBE" "$IMAGE" size) == '3200x2000' ]] || {
  echo "new capture after disconnect did not use native output scale"
  exit 1
}

echo 'window captures kept native pixels and followed scale changes, output moves, fullscreen, and capture-scale overrides'
