#!/usr/bin/env bash
# A tile's left or top edge follows a border drag, and on release the tile slides back to where that edge started.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CFG'

[animation]
enabled = false

[input]
tiled_border_resize = true

[layout.scrolling]
center_underfull_strip = false
CFG
"$UMBRIEL" msg config-reload > /dev/null

foot --title=edge sh -c 'sleep 120' > /dev/null 2>&1 &
await_window edge
"$UMBRIEL" settle > /dev/null
start=$(window_by_title edge)

# Drags one edge 150 px inward, checking the tile mid-drag and after release; $1 is the axis, $2 and $3 the press.
drag_start_edge() {
  local axis=$1 x=$2 y=$3 dx=0 dy=0 held released
  [[ $axis == x ]] && dx=150 || dy=150
  pointer_hold 1280 720 move "$x" "$y" press 272 move $((x + dx / 2)) $((y + dy / 2)) move $((x + dx)) $((y + dy)) \
    -- release 272
  "$UMBRIEL" settle > /dev/null
  held=$(window_by_title edge | jq -r ".$axis")
  pointer_release
  "$UMBRIEL" settle > /dev/null
  released=$(window_by_title edge | jq -r ".$axis")
  if [[ $held -ne $(($(jq -r ".$axis" <<< "$start") + 150)) || $released -ne $(jq -r ".$axis" <<< "$start") ]]; then
    echo "dragging the $axis start edge in 150 put it at $held mid-drag and $released after release"
    exit 1
  fi
}

drag_start_edge x "$(jq -r '.x - 3' <<< "$start")" "$(jq -r '.y + 300' <<< "$start")"
drag_start_edge y "$(jq -r '.x + 100' <<< "$start")" "$(jq -r '.y - 3' <<< "$start")"
