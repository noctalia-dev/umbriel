#!/usr/bin/env bash
# Buttons bound to window-move-drag and window-resize-drag drag the window under the pointer like the built-in Mod
# drags, which keep working beside them. A chord that is not bound starts no drag. On a tab bar a move drag pulls the
# tab out, whichever button it is bound to, and a resize drag leaves the tab in place.
set -euo pipefail

readonly BTN_LEFT=272
readonly BTN_RIGHT=273
readonly BTN_MIDDLE=274
readonly BTN_SIDE=275

cat >> "$UMBRIEL_CONFIG" <<'EOC'

[animation]
enabled = false

[[window_rule]]
match.title = "^dragged$"
default_floating = true
default_floating_size_px = { width = 400, height = 300 }
default_position = { x = 200, y = 150, anchor = "top_left" }

[keybinds]
"Alt+MouseLeft" = "window-move-drag"
"Alt+MouseMiddle" = "window-resize-drag"
"Alt+MouseBack" = "window-move-drag"
"Ctrl+MouseLeft" = "window-resize-drag"
EOC
"$UMBRIEL" msg config-reload > /dev/null

open_window() {
  foot --title="$1" sh -c 'sleep 120' > /dev/null 2>&1 &
  for _ in $(seq 60); do
    "$UMBRIEL" windows --json | jq -e --arg title "$1" 'any(.title == $title)' > /dev/null && break
    sleep 0.1
  done
  "$UMBRIEL" settle
}

open_window dragged

window_box() {
  "$UMBRIEL" windows --json | jq -r '.[0] | "\(.x) \(.y) \(.w) \(.h)"'
}

# Drags by 60,40 from the lower right part of the window, and expects the box to change by the given amounts.
expect_drag() {
  local modifier=$1 button=$2 moved_x=$3 moved_y=$4 grown_w=$5 grown_h=$6
  local x y w h box
  read -r x y w h <<< "$(window_box)"
  local from_x=$((x + w * 4 / 5)) from_y=$((y + h * 4 / 5))
  "$UMBRIEL_POINTER_CLIENT" 1280 720 mod "$modifier" move "$from_x" "$from_y" press "$button" \
    move $((from_x + 30)) $((from_y + 20)) move $((from_x + 60)) $((from_y + 40)) release "$button" mod none
  "$UMBRIEL" settle
  box=$(window_box)
  # foot rounds its size down to whole cells.
  if ! jq -en --argjson got "[${box// /,}]" \
    --argjson want "[$((x + moved_x)),$((y + moved_y)),$((w + grown_w)),$((h + grown_h))]" \
    '[$got, $want] | transpose | all(.[0] - .[1] | fabs <= 20)' > /dev/null; then
    echo "$modifier + button $button: $x $y $w $h became $box"
    exit 1
  fi
}

expect_drag alt "$BTN_LEFT" 60 40 0 0
expect_drag alt "$BTN_MIDDLE" 0 0 60 40
expect_drag alt "$BTN_RIGHT" 0 0 0 0
expect_drag logo "$BTN_LEFT" 60 40 0 0
expect_drag logo "$BTN_RIGHT" 0 0 60 40

kill "$("$UMBRIEL" windows --json | jq '.[0].pid')"
open_window tab-a
open_window tab-b
"$UMBRIEL" msg window-consume-left > /dev/null
"$UMBRIEL" msg column-toggle-tabbed > /dev/null
"$UMBRIEL" settle

# Drags the shown tab from its slot to the right of its column, and expects the windows to share that many columns.
expect_columns_after_tab_drag() {
  local modifier=$1 button=$2 columns=$3 x y
  # The bar is 24 px tall and ends a 2 px border and an 8 px gap above the window.
  read -r x y <<< "$("$UMBRIEL" windows --json | jq -r '
    .[] | select(.title == "tab-b") | "\(.x + (.w * 3 / 4 | floor)) \(.y - 2 - 8 - 12)"
  ')"
  "$UMBRIEL_POINTER_CLIENT" 1280 720 mod "$modifier" move "$x" "$y" press "$button" \
    move $((x + 40)) $((y + 200)) move 1000 360 release "$button" mod none
  "$UMBRIEL" settle
  if ! "$UMBRIEL" windows --json | jq -e --argjson columns "$columns" \
    'map(.column) | unique | length == $columns' > /dev/null; then
    echo "$modifier + button $button on a tab: expected $columns column(s): $("$UMBRIEL" windows --json | jq -c 'map([.title, .column, .tabbed])')"
    exit 1
  fi
}

expect_columns_after_tab_drag control "$BTN_LEFT" 1
expect_columns_after_tab_drag alt "$BTN_SIDE" 2

echo "bound and built-in window drags both move and resize, and a bound move drag pulls out a tab"
