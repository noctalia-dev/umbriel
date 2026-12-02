#!/usr/bin/env bash
# A layer surface that maps without changing the usable area, such as an OSD shown as focus moves, must not re-arrange
# the workspace: that arrange is unanimated and, landing before the focus scroll is flushed, would carry the strip to its
# target in one frame.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly SHOT="$UMBRIEL_RUNTIME_DIR/layer-commit-keeps-scroll.png"
readonly LAYER_LOG="$UMBRIEL_RUNTIME_DIR/layer.log"
readonly GREEN='g > 0.8 && r < 0.2 && b < 0.2'

# A slow refresh keeps the focus request and the layer's first commit inside one frame.
printf '\n[layout.scrolling]\ndefault_extent_fraction = 0.5\n\n[colors]\nbackdrop = "#000000FF"\n\n[output.HEADLESS-1]\nmode = "1280x720@10"\n' >> "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle
"$UMBRIEL" clock-freeze

spawn_client() {
  FILL_COLOR=$2 RESIZE_FILL_COLOR=$2 "$UMBRIEL_UNMAP_CLIENT" "$1" 400 300 > "$UMBRIEL_RUNTIME_DIR/$1.log" 2>&1 &
}

wait_for_windows() {
  for _ in $(seq 60); do
    [[ $("$UMBRIEL" windows --json | jq 'length') -eq $1 ]] && return 0
    sleep 0.25
  done
  echo "timed out waiting for $1 windows, saw $("$UMBRIEL" windows --json | jq 'length')"
  return 1
}

finish() {
  "$UMBRIEL" clock-advance 10000
  "$UMBRIEL" settle
}

green_box() {
  grim "$SHOT"
  "$UMBRIEL_PIXEL_PROBE" "$SHOT" bbox "$GREEN"
}

spawn_client scroll-blue 0xFF0000FF
wait_for_windows 1
spawn_client scroll-magenta 0xFFFF00FF
wait_for_windows 2
spawn_client scroll-green 0xFF00FF00
wait_for_windows 3
"$UMBRIEL" msg window-focus-left > /dev/null
"$UMBRIEL" msg window-focus-left > /dev/null
finish
start=$(green_box)

mkfifo "$UMBRIEL_RUNTIME_DIR/layer.fifo"
"$UMBRIEL_LAYER_CLIENT" HEADLESS-1 0 overlay-layer commit-on-stdin < "$UMBRIEL_RUNTIME_DIR/layer.fifo" \
  > "$LAYER_LOG" 2>&1 &
exec {layer_fd}> "$UMBRIEL_RUNTIME_DIR/layer.fifo"
await_lines "$LAYER_LOG" waiting 1

# The OSD maps right after the focus request, before the scroll it starts is flushed.
"$UMBRIEL" msg window-focus-right > /dev/null
"$UMBRIEL" msg window-focus-right > /dev/null
printf '\n' >&"$layer_fd"
await_lines "$LAYER_LOG" ready 1
"$UMBRIEL" clock-advance 40
midway=$(green_box)
finish
landed=$(green_box)

if [[ $start == "$landed" ]]; then
  echo "focusing the green column did not scroll the strip: green stayed at $landed"
  exit 1
fi
if [[ $midway == "$landed" ]]; then
  echo "mapping a layer surface landed the focus scroll at once: green was at $landed 40 ms in (started at $start)"
  exit 1
fi
