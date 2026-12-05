#!/usr/bin/env bash
# Floating one window out of a shared column holds the remaining tile at its old box until its client redraws at the
# grown size, even with animations off. Without the hold, the old buffer showed centered in the taller box for a frame,
# leaving a see-through gap above it.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'EOF2'

[colors]
backdrop = "#000000FF"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[layout]
mode = "scrolling"
gap = 0

[layout.scrolling]
default_extent_fraction = 1.0

[animation]
enabled = false
EOF2
"$UMBRIEL" msg config-reload > /dev/null

red_bounds() {
  "$UMBRIEL_PIXEL_PROBE" "$1" bbox 'r > 0.6 && g < 0.08 && b < 0.08'
}

expect_red() {
  local label=$1 shot=$2 expected=$3 bounds
  grim "$shot"
  bounds=$(red_bounds "$shot")
  if [[ $bounds != "$expected" ]]; then
    echo "$label: expected red at $expected, got $bounds"
    exit 1
  fi
}

fifo="$UMBRIEL_RUNTIME_DIR/top-control"
mkfifo "$fifo"
exec {control_fd}<>"$fifo"
log="$UMBRIEL_RUNTIME_DIR/top.log"
FILL_COLOR=0xFFFF0000 FOLLOW_CONFIGURES=1 RESIZE_ON_STDIN=1 \
  "$UMBRIEL_UNMAP_CLIENT" top 1280 720 < "$fifo" > "$log" 2>&1 &
await_window top
FILL_COLOR=0xFF0000FF "$UMBRIEL_UNMAP_CLIENT" bottom 600 300 > "$UMBRIEL_RUNTIME_DIR/bottom.log" 2>&1 &
await_window bottom
"$UMBRIEL" msg window-consume-left > /dev/null
await_lines "$log" 'resize-pending 1280x360' 1 0.025
echo r >&"$control_fd"
await_lines "$log" 'resized 1280x360' 1 0.025
"$UMBRIEL" settle
expect_red "top tile in the shared column" "$UMBRIEL_RUNTIME_DIR/shared.png" "0 0 1280 360"

# Animation time only moves by clock-advance, so the compositor's fixed redraw wait cannot release the hold before the
# screenshot; clients still configure and commit in real time.
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg window-toggle-floating "$(window_by_title bottom | jq -r .id)" > /dev/null
await_lines "$log" 'resize-pending 1280x720' 1 0.025
expect_red "top tile before its client redrew" "$UMBRIEL_RUNTIME_DIR/held.png" "0 0 1280 360"

echo r >&"$control_fd"
await_lines "$log" 'resized 1280x720' 1 0.025
"$UMBRIEL" clock-advance 1 > /dev/null
expect_red "top tile after its client redrew" "$UMBRIEL_RUNTIME_DIR/grown.png" "0 0 1280 720"

echo "the remaining tile held its box until its client redrew"
