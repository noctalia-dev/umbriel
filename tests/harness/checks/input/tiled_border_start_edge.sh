#!/usr/bin/env bash
# Shrinking a tile from a left or top edge with nothing beyond it keeps the tile against that side, leaving no space.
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
before=$(window_by_title edge)

x=$(jq -r '.x - 3' <<< "$before")
y=$(jq -r '.y + 300' <<< "$before")
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$x" "$y" press 272 move $((x + 75)) "$y" move $((x + 150)) "$y" release 272
"$UMBRIEL" settle > /dev/null
x=$(jq -r '.x + 100' <<< "$before")
y=$(jq -r '.y - 3' <<< "$before")
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$x" "$y" press 272 move "$x" $((y + 75)) move "$x" $((y + 150)) release 272
"$UMBRIEL" settle > /dev/null

after=$(window_by_title edge)
expected=$(jq -c '[.x, .y, .w - 150, .h - 150]' <<< "$before")
actual=$(jq -c '[.x, .y, .w, .h]' <<< "$after")
if [[ $actual != "$expected" ]]; then
  echo "after shrinking from the left and top edges: [x,y,w,h] $actual, expected $expected"
  exit 1
fi
