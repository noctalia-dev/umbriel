#!/usr/bin/env bash
# A tile's left or top edge follows an edge drag, and on release the tile slides back to where that edge started. The
# keyboard and Mod+right-drag still leave the first column's left edge alone.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CFG'

[animation]
enabled = false

[input]
tiled_edge_resize = true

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

before=$(window_by_title edge | jq -c '[.x, .y, .w, .h]')
"$UMBRIEL" msg window-modify-width-left 0.1 > /dev/null
"$UMBRIEL" settle > /dev/null
read -r x y < <(window_by_title edge | jq -r '"\(.x + 30) \(.y + 300)"')
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$x" "$y" mod logo press 273 move $((x + 50)) "$y" move $((x + 100)) "$y" \
  release 273 mod none
"$UMBRIEL" settle > /dev/null
if [[ $(window_by_title edge | jq -c '[.x, .y, .w, .h]') != "$before" ]]; then
  echo "the keyboard or Mod+right-drag moved the first column's left edge: $(window_by_title edge | jq -c '[.x, .w]')"
  exit 1
fi
