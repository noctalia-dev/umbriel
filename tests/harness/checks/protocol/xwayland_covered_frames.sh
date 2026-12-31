#!/usr/bin/env bash
# harness: xwayland=true
# An X11 window fully covered by an opaque window keeps the background frame-callback tick, and background_render
# raises it to the refresh rate. Uncovering the window hands its pacing back to the output.
set -euo pipefail
source "$UMBRIEL_REPO/tests/harness/undrawn_frames_lib.sh"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation]
enabled = false

[[window_rule]]
match.title = "^cover$"
default_floating = true
default_position = { x = 100, y = 100, anchor = "top_left" }

# Inset from the cover, whose rounded corners leave what is under them visible.
[[window_rule]]
match.title = "^xpresent$"
default_floating = true
default_position = { x = 150, y = 150, anchor = "top_left" }
background_render = false
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
start_x_client
"$UMBRIEL" settle
expect_rate "drawn" 40 75
drawn=$rate

OPAQUE_BUFFER=1 "$NATIVE_CLIENT" cover 600 500 > "$UMBRIEL_RUNTIME_DIR/cover.log" 2>&1 &
cover_pid=$!
wait_for_windows 2
"$UMBRIEL" settle
if ! "$UMBRIEL" windows --json | jq -e '(.[] | select(.title == "cover")) as $c | .[] | select(.title == "xpresent")
    | .x >= $c.x and .y >= $c.y and .x + .w <= $c.x + $c.w and .y + .h <= $c.y + $c.h' > /dev/null; then
  echo "the cover should contain the X11 window: $("$UMBRIEL" windows --json | jq -c '[.[] | {title, x, y, w, h}]')"
  exit 1
fi
expect_rate "covered without the rule" 6 14
covered=$rate
set_background_render true
expect_rate "covered with background_render" 40 75
ruled=$rate

kill "$cover_pid"
wait_for_windows 1
"$UMBRIEL" settle
# More than one completion per frame would mean the output and the timer both paced the window.
expect_rate "uncovered with background_render" 40 75
echo "presents per second: $drawn drawn, $covered covered, $ruled covered with background_render, $rate uncovered"
