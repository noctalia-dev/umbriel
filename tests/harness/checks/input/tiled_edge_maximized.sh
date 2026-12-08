#!/usr/bin/env bash
# A maximized tile, in any layout, and a window confining the pointer keep the clicks and the pointer on their edge
# band, which an edge drag cannot use.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CFG'

[animation]
enabled = false

[input]
tiled_edge_resize = true

[layout]
mode = "dwindle"
CFG
"$UMBRIEL" msg config-reload > /dev/null

log=$UMBRIEL_RUNTIME_DIR/maximized.log
mkfifo "$UMBRIEL_RUNTIME_DIR/maximized.fifo"
exec {control_fd}<>"$UMBRIEL_RUNTIME_DIR/maximized.fifo"
POINTER_CONSTRAINT_CONTROL=1 LOG_POINTER_INPUT=1 "$UMBRIEL_SEAT_LOG_CLIENT" maximized \
  <&"$control_fd" > "$log" 2>&1 &
await_window maximized
foot --title=beside sh -c 'sleep 120' > /dev/null 2>&1 &
await_window beside
"$UMBRIEL" msg window-focus "$(window_by_title maximized | jq -r '.id')" > /dev/null

count() { grep -c "^$1" "$log" || true; }
# Clicks at ($2, $3) and fails with $1 unless the window gets the click and keeps its state.
expect_click() {
  local before state
  before=$(count pointer-button)
  state=$(window_by_title maximized | jq -c '[.maximized, .maximized_to_edges, .x, .w]')
  "$UMBRIEL_POINTER_CLIENT" 1280 720 move "$2" "$3" press 272 release 272
  "$UMBRIEL" settle > /dev/null
  if [[ $(count pointer-button) -eq $before || $(window_by_title maximized | jq -c '[.maximized, .maximized_to_edges, .x, .w]') != "$state" ]]; then
    echo "$1: the click never reached the window or changed it from $state"
    exit 1
  fi
}

# The right edge borders the window beside it in the dwindle tree.
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" settle > /dev/null
window=$(window_by_title maximized)
expect_click "dwindle, maximized" "$(jq -r '.x + .w - 2' <<< "$window")" "$(jq -r '.y + 300' <<< "$window")"
"$UMBRIEL" msg window-toggle-maximize > /dev/null

"$UMBRIEL" msg workspace-set-layout scrolling > /dev/null
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" settle > /dev/null
window=$(window_by_title maximized)
expect_click "scrolling, maximized" "$(jq -r '.x + 2' <<< "$window")" "$(jq -r '.y + 300' <<< "$window")"
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" msg window-toggle-maximize-to-edges > /dev/null
"$UMBRIEL" settle > /dev/null
expect_click "scrolling, maximized to edges" 1 300
"$UMBRIEL" msg window-toggle-maximize-to-edges > /dev/null
"$UMBRIEL" settle > /dev/null

# A pointer the window confines to its left half, pushed onto its left edge band, stays with the window.
window=$(window_by_title maximized)
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$(jq -r '.x + (.w / 4 | floor)' <<< "$window")" "$(jq -r '.y + 300' <<< "$window")"
"$UMBRIEL" settle > /dev/null
printf c >&"$control_fd"
await_lines "$log" 'pointer-confined' 1 0.025
leaves=$(count pointer-leave)
"$UMBRIEL_POINTER_CLIENT" 1280 720 relative -500 0 relative -500 0
"$UMBRIEL" settle > /dev/null
if [[ $(count pointer-leave) -ne $leaves || $(count pointer-unconfined) -ne 0 ]]; then
  echo "pushing a confined pointer onto the edge band took it from the window: $(tail -4 "$log" | tr '\n' '|')"
  exit 1
fi
