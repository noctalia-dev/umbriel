#!/usr/bin/env bash
# harness: xwayland=true
# Nobody sees a window on a powered-off output, so an undrawn X11 window there gets no background frame callbacks, with or
# without background_render, and gets them back on power-on.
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

for rule in false true; do
  set_background_render "$rule"
  if [[ $rule == true ]]; then min=40 max=75; else min=6 max=14; fi
  "$UMBRIEL" msg dpms-off HEADLESS-1 > /dev/null
  expect_rate "powered off, rule $rule" 0 3
  "$UMBRIEL" msg dpms-on HEADLESS-1 > /dev/null
  expect_rate "powered on again, rule $rule" "$min" "$max"
done
echo "an X11 window scrolled off its output stopped while the output was off and resumed after, with and without the rule"
