#!/usr/bin/env bash
# harness: xwayland=true
# A managed floating X11 window may place itself with a client move request.
# Steam's notification toasts repin their bottom edge this way as they grow.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly TITLE=xwayland-client-move
readonly CLIENT_LOG="$UMBRIEL_RUNTIME_DIR/client-move.log"
client_pid=

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[animation]
enabled = false
[animation.dim_unfocused]
enabled = false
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
  local pattern=$1 phase=$2 actual
  for _ in $(seq 100); do
    actual=$(window)
    if [[ $actual =~ ^${pattern// / }$ ]]; then return 0; fi
    sleep 0.025
  done
  echo "$phase: expected geometry '$pattern', got '$actual'"
  cat "$CLIENT_LOG"
  return 1
}

fifo="$UMBRIEL_RUNTIME_DIR/client-move.control"
mkfifo "$fifo"
exec {control_fd}<> "$fifo"
"$UMBRIEL_XWAYLAND_POPUP_CLIENT" "$TITLE" <&"$control_fd" > "$CLIENT_LOG" 2>&1 &
client_pid=$!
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

# Compositor guards still hold: a move the title bar could not reach or fully off-screen is clamped.
send 'geometry 5000 5000 300 160'
for _ in $(seq 100); do
  actual=$(window)
  read -r x y _ <<< "$actual"
  if ((x <= 1205 && y <= 680)); then break; fi
  sleep 0.025
done
actual=$(window)
read -r x y _ <<< "$actual"
if ((x > 1205 || y > 680)); then
  echo "offscreen client move was not clamped: '$actual'"
  cat "$CLIENT_LOG"
  exit 1
fi

send quit
wait "$client_pid"
exec {control_fd}>&-
echo 'managed floating X11 windows honor client move requests within the keep-visible clamp'
