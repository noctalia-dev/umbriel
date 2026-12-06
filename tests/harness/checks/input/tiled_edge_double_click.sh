#!/usr/bin/env bash
# Double-clicking the gap between two columns gives them equal widths, keeping their combined width.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CFG'

[animation]
enabled = false

[input]
tiled_edge_resize = true
CFG
"$UMBRIEL" msg config-reload > /dev/null

for title in even-a even-b; do
  foot --title="$title" sh -c 'sleep 120' > /dev/null 2>&1 &
  await_window "$title"
done
"$UMBRIEL" msg window-set-primary-extent 0.3 > /dev/null
"$UMBRIEL" settle > /dev/null

a=$(window_by_title even-a | jq -r '.w')
b=$(window_by_title even-b | jq -r '.w')
window=$(window_by_title even-b)
x=$(jq -r '.x - 3' <<< "$window")
y=$(jq -r '.y + (.h / 2 | floor)' <<< "$window")
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$x" "$y" press 272 release 272 press 272 release 272
"$UMBRIEL" settle > /dev/null

evened_a=$(window_by_title even-a | jq -r '.w')
evened_b=$(window_by_title even-b | jq -r '.w')
if (( a == b || evened_a - evened_b > 1 || evened_b - evened_a > 1 || evened_a + evened_b != a + b )); then
  echo "double-clicking the gap turned widths $a and $b into $evened_a and $evened_b"
  exit 1
fi
