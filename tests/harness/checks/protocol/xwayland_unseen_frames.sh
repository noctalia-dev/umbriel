#!/usr/bin/env bash
# harness: xwayland=true
# Nobody sees a window behind the session lock or on a powered-off output, so an undrawn X11 window there gets no
# background frame callbacks, and gets them back on unlock or power-on. The lock covers the background_render pacing and
# the power-off the background tick.
set -euo pipefail
source "$UMBRIEL_REPO/tests/harness/undrawn_frames_lib.sh"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation]
enabled = false

[layout.scrolling]
default_extent_fraction = 1.0
center_focused = "never"

[[window_rule]]
match.title = "^xpresent$"
background_render = false
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
start_x_client
"$NATIVE_CLIENT" cover 400 300 > "$UMBRIEL_RUNTIME_DIR/cover.log" 2>&1 &
wait_for_windows 2
"$UMBRIEL" settle

"$UMBRIEL" msg dpms-off HEADLESS-1 > /dev/null
expect_rate "powered off without the rule" 0 3
"$UMBRIEL" msg dpms-on HEADLESS-1 > /dev/null
expect_rate "powered on again without the rule" 6 14

set_background_render true
mkfifo "$UMBRIEL_RUNTIME_DIR/lock.fifo"
exec {lock_fd}<> "$UMBRIEL_RUNTIME_DIR/lock.fifo"
wait_for_lock_log() {
  for _ in $(seq 50); do
    grep -q "^$1" "$UMBRIEL_RUNTIME_DIR/lock.log" && return 0
    sleep 0.1
  done
  echo "the lock client never reported $1: $(< "$UMBRIEL_RUNTIME_DIR/lock.log")"
  exit 1
}
"$UMBRIEL_LOCK_CLIENT" <&"$lock_fd" > "$UMBRIEL_RUNTIME_DIR/lock.log" 2>&1 &
wait_for_lock_log locked
expect_rate "locked with background_render" 0 3
echo unlock >&"$lock_fd"
wait_for_lock_log unlocked
expect_rate "unlocked with background_render" 40 75
echo "an X11 window scrolled off its output stopped while powered off or locked, and resumed after"
