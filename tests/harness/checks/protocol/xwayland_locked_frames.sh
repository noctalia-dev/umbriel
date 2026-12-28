#!/usr/bin/env bash
# harness: xwayland=true
# Nobody sees a window behind the session lock, so an undrawn X11 window there gets no background frame callbacks, with or
# without background_render, and gets them back on unlock.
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

for rule in false true; do
  set_background_render "$rule"
  if [[ $rule == true ]]; then min=40 max=75; else min=6 max=14; fi
  "$UMBRIEL_LOCK_CLIENT" <&"$lock_fd" > "$UMBRIEL_RUNTIME_DIR/lock.log" 2>&1 &
  wait_for_lock_log locked
  expect_rate "locked, rule $rule" 0 3
  echo unlock >&"$lock_fd"
  wait_for_lock_log unlocked
  kill $! 2> /dev/null || true
  expect_rate "unlocked, rule $rule" "$min" "$max"
done
echo "an X11 window scrolled off its output stopped behind the session lock and resumed on unlock, with and without the rule"
