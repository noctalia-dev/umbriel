#!/usr/bin/env bash
# Double-clicking the gap between two columns gives each half the screen, side by side, as a maximized tile spans it.
# A centered master, whose edges move together, and the column beside it end up the same width.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CFG'

[animation]
enabled = false

[input]
tiled_edge_resize = true

[layout.master]
position = "center"
CFG
"$UMBRIEL" msg config-reload > /dev/null

for title in even-a even-b; do
  foot --title="$title" sh -c 'sleep 120' > /dev/null 2>&1 &
  await_window "$title"
done
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" settle > /dev/null
screen=$(window_by_title even-b | jq -c '[.x, .x + .w]')
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" msg window-set-primary-extent 0.3 > /dev/null
"$UMBRIEL" settle > /dev/null

window=$(window_by_title even-b)
x=$(jq -r '.x - 3' <<< "$window")
y=$(jq -r '.y + (.h / 2 | floor)' <<< "$window")
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$x" "$y" press 272 release 272 press 272 release 272
"$UMBRIEL" settle > /dev/null

a=$(window_by_title even-a)
b=$(window_by_title even-b)
halves=$(jq -nc --argjson a "$a" --argjson b "$b" '[$a.x, $b.x + $b.w, $a.w - $b.w]')
if [[ $halves != "$(jq -c '. + [0]' <<< "$screen")" ]]; then
  echo "double-clicking the gap left [left, right, width difference] at $halves, expected the screen $screen"
  exit 1
fi

"$UMBRIEL" msg workspace-set-layout master > /dev/null
"$UMBRIEL" settle > /dev/null
read -r gap_x gap_y < <("$UMBRIEL" windows --json | jq -r 'min_by(.x) | "\(.x + .w + 3) \(.y + (.h / 2 | floor))"')
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$gap_x" "$gap_y" press 272 release 272 press 272 release 272
"$UMBRIEL" settle > /dev/null
widths=$("$UMBRIEL" windows --json | jq -c 'sort_by(.x) | map(.w)')
if [[ $(jq '.[0] - .[1] | fabs' <<< "$widths") -gt 1 ]]; then
  echo "double-clicking beside a centered master left the widths at $widths"
  exit 1
fi
