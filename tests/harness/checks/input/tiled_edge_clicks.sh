#!/usr/bin/env bash
# A tile's edge can be grabbed a few pixels inside its window, where the window gets no click; deeper in, it does. A
# maximized tile, in any layout, and a window confining the pointer keep the clicks and the pointer on that band. A
# maximized dwindle tile's border does not resize the tiles hidden under it.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CFG'

[animation]
enabled = false

[input]
tiled_edge_resize = true
CFG
"$UMBRIEL" msg config-reload > /dev/null

log=$UMBRIEL_RUNTIME_DIR/clicked.log
mkfifo "$UMBRIEL_RUNTIME_DIR/clicked.fifo"
exec {control_fd}<>"$UMBRIEL_RUNTIME_DIR/clicked.fifo"
POINTER_CONSTRAINT_CONTROL=1 LOG_POINTER_INPUT=1 "$UMBRIEL_SEAT_LOG_CLIENT" clicked \
  <&"$control_fd" > "$log" 2>&1 &
await_window clicked
"$UMBRIEL" settle > /dev/null

count() { grep -c "^$1" "$log" || true; }
width() { window_by_title clicked | jq -r '.w'; }

# Presses `$1` px inside the right edge and drags 60 px right; fails with $2 unless the width grew ($3 = 1) or stayed
# ($3 = 0) and the window got clicks ($4 = 1) or none ($4 = 0).
drag_from_inside() {
  local window right y before clicks grew got
  window=$(window_by_title clicked)
  right=$(jq -r '.x + .w' <<< "$window")
  y=$(jq -r '.y + (.h / 2 | floor)' <<< "$window")
  before=$(width)
  clicks=$(count pointer-button)
  "$UMBRIEL_POINTER_CLIENT" 1280 720 move $((right - $1)) "$y" press 272 move $((right + 30)) "$y" \
    move $((right + 60)) "$y" release 272
  "$UMBRIEL" settle > /dev/null
  grew=$(($(width) > before ? 1 : 0))
  got=$(($(count pointer-button) > clicks ? 1 : 0))
  if [[ $grew -ne $3 || $got -ne $4 ]]; then
    echo "$2: the width went $before -> $(width) and the window saw $(($(count pointer-button) - clicks)) clicks"
    exit 1
  fi
}

drag_from_inside 2 "a drag from 2 px inside the edge" 1 0
drag_from_inside 8 "a drag from 8 px inside the edge" 0 1

# Clicks at ($2, $3) and fails with $1 unless the window gets the click and keeps its state.
expect_click() {
  local before state
  before=$(count pointer-button)
  state=$(window_by_title clicked | jq -c '[.maximized, .maximized_to_edges, .x, .w]')
  "$UMBRIEL_POINTER_CLIENT" 1280 720 move "$2" "$3" press 272 release 272
  "$UMBRIEL" settle > /dev/null
  if [[ $(count pointer-button) -eq $before \
    || $(window_by_title clicked | jq -c '[.maximized, .maximized_to_edges, .x, .w]') != "$state" ]]; then
    echo "$1: the click never reached the window or changed it from $state"
    exit 1
  fi
}

foot --title=beside sh -c 'sleep 120' > /dev/null 2>&1 &
await_window beside
"$UMBRIEL" msg workspace-set-layout dwindle > /dev/null
"$UMBRIEL" msg window-focus "$(window_by_title clicked | jq -r '.id')" > /dev/null

# The right edge borders the window beside it in the dwindle tree.
seam=$(($(window_by_title beside | jq -r '.x') - 3))
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" settle > /dev/null
window=$(window_by_title clicked)
expect_click "dwindle, maximized" "$(jq -r '.x + .w - 2' <<< "$window")" "$(jq -r '.y + 300' <<< "$window")"
y=$(jq -r '.y - 1' <<< "$window")
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$seam" "$y" press 272 move $((seam - 30)) "$y" move $((seam - 60)) "$y" release 272
"$UMBRIEL" settle > /dev/null
if [[ $(window_by_title clicked | jq -r '.maximized') != true ]]; then
  echo "dragging the maximized tile's border resized the tiles under it: $("$UMBRIEL" windows --json)"
  exit 1
fi
"$UMBRIEL" msg window-toggle-maximize > /dev/null

"$UMBRIEL" msg workspace-set-layout scrolling > /dev/null
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" settle > /dev/null
window=$(window_by_title clicked)
expect_click "scrolling, maximized" "$(jq -r '.x + 2' <<< "$window")" "$(jq -r '.y + 300' <<< "$window")"
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" msg window-toggle-maximize-to-edges > /dev/null
"$UMBRIEL" settle > /dev/null
expect_click "scrolling, maximized to edges" 1 300
"$UMBRIEL" msg window-toggle-maximize-to-edges > /dev/null
"$UMBRIEL" settle > /dev/null

# A pointer the window confines to its left half, pushed onto its left edge band, stays with the window.
window=$(window_by_title clicked)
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
