#!/usr/bin/env bash
# Buttons bound to window-move-drag and window-resize-drag drag the window under the pointer like the built-in Mod
# drags, which keep working beside them. A chord that is not bound starts no drag.
set -euo pipefail

readonly BTN_LEFT=272
readonly BTN_RIGHT=273
readonly BTN_MIDDLE=274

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
EOC
"$UMBRIEL" msg config-reload > /dev/null

foot --title=dragged sh -c 'sleep 120' > /dev/null 2>&1 &
for _ in $(seq 60); do
  [[ $("$UMBRIEL" windows --json | jq 'length') == 1 ]] && break
  sleep 0.1
done
"$UMBRIEL" settle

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

echo "bound and built-in window drags both move and resize"
