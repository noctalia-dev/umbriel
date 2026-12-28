#!/usr/bin/env bash
# harness: xwayland=true
# Scrolling an X11 window off its output drops it from the output's pacing to the background frame-callback tick, or to
# the refresh rate with background_render. X11 has no suspended state, and without callbacks Xwayland completes each
# synchronous Present only on its one-second fallback.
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

for rule in false true; do
  "$UMBRIEL" msg window-focus-left > /dev/null
  set_background_render "$rule"
  expect_rate "drawn, rule $rule" 40 75
  # Only the scroll itself can start the background tick here: no window maps and no rule changes.
  "$UMBRIEL" msg window-focus-right > /dev/null
  "$UMBRIEL" settle
  if ! "$UMBRIEL" windows --json | jq -e '(.[] | select(.title == "cover")) as $c | .[] | select(.title == "xpresent")
      | .visible and .x + .w <= $c.x' > /dev/null; then
    echo "the X11 window should be scrolled off its output on the active workspace: $("$UMBRIEL" windows --json)"
    exit 1
  fi
  if [[ $rule == true ]]; then min=40 max=75; else min=6 max=14; fi
  expect_rate "scrolled off, rule $rule" "$min" "$max"
done
echo "an X11 window scrolled off its output kept the background tick, and the refresh rate with background_render"
