#!/usr/bin/env bash
# harness: xwayland=true
# A managed floating X11 window may place itself with a client move request.
# Steam's notification toasts repin their bottom edge this way as they grow.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly TITLE=xwayland-client-move
readonly CLIENT_LOG="$UMBRIEL_RUNTIME_DIR/client-move.log"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[animation]
enabled = true
[animation.windows_move]
enabled = true
duration_ms = 1000
curve = "linear"
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
[appearance.title_bar]
mode = "off"
[appearance.shadow]
enabled = false

[[window_rule]]
match.title = "^xwayland-client-move$"
default_floating = true
default_pinned = true
default_focused = false
default_position = { x = 10, y = 10, anchor = "bottom_right" }
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

window() {
  "$UMBRIEL" windows --json | jq -r --arg title "$TITLE" '.[] | select(.title == $title) | "\(.x) \(.y) \(.w) \(.h)"'
}

expect_geometry() {
  local expected=$1 phase=$2 actual
  for _ in $(seq 100); do
    actual=$(window)
    if [[ $actual == "$expected" ]]; then return 0; fi
    sleep 0.025
  done
  echo "$phase: expected geometry '$expected', got '$actual'"
  cat "$CLIENT_LOG"
  return 1
}

fifo="$UMBRIEL_RUNTIME_DIR/client-move.control"
mkfifo "$fifo"
exec {control_fd}<> "$fifo"
"$UMBRIEL_XWAYLAND_POPUP_CLIENT" "$TITLE" <&"$control_fd" > "$CLIENT_LOG" 2>&1 &
await_lines "$CLIENT_LOG" ready 1 0.025
send() { printf '%s\n' "$@" >&"$control_fd"; }

# 1280x720 headless output: the rule opens the 300x160 window 10px inside the bottom-right corner.
send map
expect_geometry '970 550 300 160' 'rule placement'

# A client move request repositions a floating X11 window.
send 'geometry 400 200 300 160'
expect_geometry '400 200 300 160' 'client move'

# A client resize keeps the requested top edge rather than snapping back to the rule position.
send 'geometry 400 200 300 200'
expect_geometry '400 200 300 200' 'client move and resize'

# A request may name one axis only; the other stays.
send move-y
expect_geometry '400 220 300 200' 'single-axis move'

# The clamp keeps a quarter of the width, at most 75px, inside the output.
send 'geometry 5000 300 300 200'
expect_geometry '1205 300 300 200' 'offscreen client move'

# A resize that repeats the position the client last saw does not undo a compositor move in flight.
"$UMBRIEL" settle > /dev/null
"$UMBRIEL" clock-freeze > /dev/null
id=$(window_by_title "$TITLE" | jq -r .id)
"$UMBRIEL" msg window-move-by -400 0 --window "$id" > /dev/null
send 'geometry 1205 300 300 160'
expect_geometry '805 300 300 160' 'resize during a compositor move'

echo 'managed floating X11 windows honor client move requests within the keep-visible clamp'
