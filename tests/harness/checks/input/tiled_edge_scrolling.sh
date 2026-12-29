#!/usr/bin/env bash
# In the scrolling layout, each on its own workspace:
# - An edge drag grows a column no wider than maximizing it, while Mod+right-drag still makes it wider than the output;
#   a column already wider than the output only shrinks by what an edge drag takes from it.
# - A tile's left or top edge follows an edge drag, and on release the tile slides back to where that edge started;
#   the keyboard and Mod+right-drag still leave the first column's left edge alone.
# - Double-clicking the gap between two columns gives each half the screen, side by side, as a maximized tile spans
#   it; beside a centered master, whose edges move together, the two end up the same width.
# - Double-clicking an outer edge with empty space beyond it stretches the tile to the screen edge; filling the width
#   maximizes it, so unmaximizing brings back its old width.
# - Dragging the gap outside a maximized tile unmaximizes and resizes it, while a click or double-click there leaves it
#   maximized.
# - The whole gap beside a fullscreen or maximized tile, up to that tile's edge, resizes the tile across it.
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

open_foot() {
  foot --title="$1" sh -c 'sleep 120' > /dev/null 2>&1 &
  await_window "$1"
  "$UMBRIEL" settle > /dev/null
}

# Maximum width.
open_foot wide
width() { window_by_title wide | jq -r '.w'; }
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" settle > /dev/null
maximized=$(width)
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" settle > /dev/null

# Both drags take the right edge to the output's edge; the centered column grows on both sides, past the output.
window=$(window_by_title wide)
x=$(jq -r '.x + .w + 3' <<< "$window")
y=$(jq -r '.y + (.h / 2 | floor)' <<< "$window")
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$x" "$y" press 272 move 1100 "$y" move 1279 "$y" release 272
"$UMBRIEL" settle > /dev/null
if [[ $(width) -ne $maximized ]]; then
  echo "an edge drag widened the column to $(width) instead of the maximized $maximized"
  exit 1
fi

window=$(window_by_title wide)
x=$(jq -r '.x + .w - 20' <<< "$window")
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$x" "$y" mod logo press 273 move 1100 "$y" move 1279 "$y" release 273 mod none
"$UMBRIEL" settle > /dev/null
if [[ $(width) -le $maximized ]]; then
  echo "Mod+right-drag stopped at $(width), no wider than the maximized $maximized"
  exit 1
fi

"$UMBRIEL" msg window-set-primary-extent 1.5 > /dev/null
"$UMBRIEL" settle > /dev/null
window=$(window_by_title wide)
wide=$(width)
x=$(jq -r '.x + 2' <<< "$window")
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$x" "$y" press 272 move $((x + 5)) "$y" move $((x + 10)) "$y" release 272
"$UMBRIEL" settle > /dev/null
if [[ $(width) -ne $((wide - 10)) ]]; then
  echo "a 10 px edge drag took a column wider than the output from $wide to $(width)"
  exit 1
fi

# Slide back.
cat >> "$UMBRIEL_CONFIG" <<'CFG'

[layout.scrolling]
center_underfull_strip = false
CFG
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
open_foot edge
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

# Double-click.
"$UMBRIEL" msg workspace-switch --index 3 > /dev/null
open_foot even-a
open_foot even-b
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
read -r gap_x gap_y < <("$UMBRIEL" windows --json \
  | jq -r '[.[] | select(.title | startswith("even-"))] | min_by(.x) | "\(.x + .w + 3) \(.y + (.h / 2 | floor))"')
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$gap_x" "$gap_y" press 272 release 272 press 272 release 272
"$UMBRIEL" settle > /dev/null
widths=$("$UMBRIEL" windows --json | jq -c '[.[] | select(.title | startswith("even-"))] | sort_by(.x) | map(.w)')
if [[ $(jq '.[0] - .[1] | fabs' <<< "$widths") -gt 1 ]]; then
  echo "double-clicking beside a centered master left the widths at $widths"
  exit 1
fi

# Stretch.
"$UMBRIEL" msg workspace-switch --index 4 > /dev/null
open_foot stretch
full=$(window_by_title stretch | jq -c --argjson screen "$screen" '$screen + [.y, .y + .h]')
"$UMBRIEL" msg window-set-primary-extent 0.5 > /dev/null
"$UMBRIEL" settle > /dev/null
half=$(window_by_title stretch | jq -c '[.x, .w]')
read -r x y < <(window_by_title stretch | jq -r '"\(.x + .w + 3) \(.y + 300)"')
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$x" "$y" press 272 release 272 press 272 release 272
"$UMBRIEL" settle > /dev/null
# Filling the width maximizes the tile, so unmaximizing gives back its half width.
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" settle > /dev/null
if [[ $(window_by_title stretch | jq -c '[.x, .w]') != "$half" ]]; then
  echo "unmaximizing a stretched tile left [x, width] at $(window_by_title stretch | jq -c '[.x, .w]'), not $half"
  exit 1
fi
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" settle > /dev/null
# Mod+right-drag from the top leaves empty space above the tile.
read -r x y < <(window_by_title stretch | jq -r '"\(.x + 300) \(.y + 20)"')
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$x" "$y" mod logo press 273 move "$x" $((y + 75)) move "$x" $((y + 150)) \
  release 273 mod none
"$UMBRIEL" settle > /dev/null
read -r x y < <(window_by_title stretch | jq -r '"\(.x + 300) \(.y - 3)"')
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$x" "$y" press 272 release 272 press 272 release 272
"$UMBRIEL" settle > /dev/null
stretched=$(window_by_title stretch | jq -c '[.x, .x + .w, .y, .y + .h]')
if [[ $stretched != "$full" ]]; then
  echo "double-clicking the right and top edges left the tile spanning $stretched, not the screen $full"
  exit 1
fi

# Beside a fullscreen or maximized tile.
"$UMBRIEL" msg workspace-switch --index 5 > /dev/null
open_foot beside
open_foot filling
y=200
for state in fullscreen maximize; do
  "$UMBRIEL" msg window-focus "$(window_by_title filling | jq -r .id)" > /dev/null
  "$UMBRIEL" msg "window-toggle-$state" > /dev/null
  "$UMBRIEL" msg window-focus "$(window_by_title beside | jq -r .id)" > /dev/null
  "$UMBRIEL" msg window-set-primary-extent 0.5 > /dev/null
  "$UMBRIEL" settle > /dev/null
  before=$(window_by_title beside | jq -r .w)
  # The last pixel before the filling tile, clear of its border.
  x=$(($(window_by_title filling | jq -r .x) - 3))
  # A press away from the last one, so the two are no double-click.
  y=$((y + 100))
  "$UMBRIEL_POINTER_CLIENT" 1280 720 move "$x" "$y" press 272 move $((x - 30)) "$y" move $((x - 60)) "$y" release 272
  "$UMBRIEL" settle > /dev/null
  after=$(window_by_title beside | jq -r .w)
  if [[ $after -ne $((before - 60)) || $(window_by_title beside | jq -r .active) != true ]]; then
    echo "a 60 px drag on the $state tile's side of the gap took the tile beside it from $before to $after"
    exit 1
  fi
  "$UMBRIEL" msg window-focus "$(window_by_title filling | jq -r .id)" > /dev/null
  "$UMBRIEL" msg "window-toggle-$state" > /dev/null
done

# From a maximized tile's own edge, at the screen edge, with another column scrolled off beyond it.
"$UMBRIEL" msg workspace-switch --index 6 > /dev/null
open_foot scrolled-off
open_foot filled
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" settle > /dev/null
state() { window_by_title filled | jq -c '[.active, .maximized, .w]'; }
width=$(window_by_title filled | jq -r .w)
"$UMBRIEL_POINTER_CLIENT" 1280 720 move 0 300 press 272 release 272 press 272 release 272
"$UMBRIEL" settle > /dev/null
if [[ $(state) != "[true,true,$width]" ]]; then
  echo "a double-click beside a maximized tile left [active, maximized, width] at $(state), from width $width"
  exit 1
fi
"$UMBRIEL_POINTER_CLIENT" 1280 720 move 0 400 press 272 move 100 400 move 200 400 release 272
"$UMBRIEL" settle > /dev/null
if [[ $(state) != "[true,false,$((width - 200))]" ]]; then
  echo "a 200 px drag beside a maximized tile left [active, maximized, width] at $(state), from width $width"
  exit 1
fi
