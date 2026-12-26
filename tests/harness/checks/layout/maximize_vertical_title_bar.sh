#!/usr/bin/env bash
# On a vertical strip, the title bar is part of the extent being centered.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'EOF'
[animation]
enabled = false
[output.HEADLESS-1]
workspace_axis = "horizontal"
[layout.scrolling]
center_focused = "always"
center_underfull_strip = false
[[window_rule]]
match.title = "^vertical-rest$"
match.is_maximized = false
match.is_fullscreen = false
default_floating = false
title_bar = "forced"
EOF
"$UMBRIEL" msg config-reload > /dev/null

# A fixed content height makes the returning bar grow the tile instead of shrinking the content.
FIXED_SIZE=1 HOLD_SIZE=1 "$UMBRIEL_SUBSURFACE_CLIENT" vertical-rest 640 480 > "$UMBRIEL_RUNTIME_DIR/vertical-rest.log" 2>&1 &
await_window vertical-rest
"$UMBRIEL" settle
window_by_title vertical-rest | jq -e '.title_bar and (.floating | not)' > /dev/null
before=$(window_by_title vertical-rest | jq .y)

expect_restored() {
  local action=$1 state=$2 after
  "$UMBRIEL" msg "$action" > /dev/null
  "$UMBRIEL" settle
  window_by_title vertical-rest | jq -e --arg state "$state" '.[$state] and (.title_bar | not)' > /dev/null
  "$UMBRIEL" msg "$action" > /dev/null
  "$UMBRIEL" settle
  after=$(window_by_title vertical-rest | jq -e 'select(.title_bar) | .y')
  [[ $after == "$before" ]] || { echo "$action moved the restored window from y=$before to y=$after"; exit 1; }
}

expect_restored window-toggle-maximize maximized
expect_restored window-toggle-maximize-to-edges maximized_to_edges
expect_restored window-toggle-fullscreen fullscreen
