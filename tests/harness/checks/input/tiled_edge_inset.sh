#!/usr/bin/env bash
# A tile's edge can be grabbed a few pixels inside its window, and the window gets no click there; deeper in, it does.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CFG'

[animation]
enabled = false

[input]
tiled_edge_resize = true
CFG
"$UMBRIEL" msg config-reload > /dev/null

log=$UMBRIEL_RUNTIME_DIR/inset.log
LOG_POINTER_INPUT=1 "$UMBRIEL_SEAT_LOG_CLIENT" inset > "$log" 2>&1 &
await_window inset
"$UMBRIEL" settle > /dev/null

width() { window_by_title inset | jq -r '.w'; }
clicks() { grep -c '^pointer-button' "$log" || true; }
# Presses `$1` px inside the right edge and drags 60 px right.
drag_from_inside() {
  local window right y
  window=$(window_by_title inset)
  right=$(jq -r '.x + .w' <<< "$window")
  y=$(jq -r '.y + (.h / 2 | floor)' <<< "$window")
  "$UMBRIEL_POINTER_CLIENT" 1280 720 move $((right - $1)) "$y" press 272 move $((right + 30)) "$y" \
    move $((right + 60)) "$y" release 272
  "$UMBRIEL" settle > /dev/null
}

before=$(width)
drag_from_inside 2
if [[ $(width) -le $before || $(clicks) -ne 0 ]]; then
  echo "a drag from 2 px inside the edge left the width $before -> $(width) and the window saw $(clicks) clicks"
  exit 1
fi

before=$(width)
drag_from_inside 8
if [[ $(width) -ne $before || $(clicks) -eq 0 ]]; then
  echo "a drag from 8 px inside the edge left the width $before -> $(width) and the window saw $(clicks) clicks"
  exit 1
fi
