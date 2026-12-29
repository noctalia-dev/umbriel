#!/usr/bin/env bash
# With title_bar_pan on, a block_move window's title bar drag still pans a scrolling strip when it starts along the
# scrolling axis, for Umbriel's and the client's own bar. A drag that starts across the axis is refused instead of
# lifting the window, its press and release stay paired at the client, and the same across-axis drag lifts the
# window once block_move is turned off with a config reload.
set -euo pipefail
source "$(dirname "$UMBRIEL_HARNESS_LIB")/title_bar.sh"
title_bar_config
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[layout]
mode = "scrolling"
[layout.scrolling]
default_extent_fraction = 0.5
title_bar_pan = true
[output.HEADLESS-1]
workspace_axis = "vertical"
[input.focus]
follows_mouse = "off"
[[window_rule]]
match.title = "^block-pan-csd"
title_bar = "off"
[[window_rule]]
match.title = "^block-pan-"
block_move = true
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

readonly BTN_LEFT=272

field() {
  title_bar_window "$1" | jq -r --arg field "$2" '.[$field]'
}

# Presses a client's center, waits for its move request, then runs the remaining pointer commands up to `mark moved`.
csd_drag() {
  local title=$1
  shift
  local log=$UMBRIEL_RUNTIME_DIR/$title.log x y requests
  x=$(title_bar_window "$title" | jq -r '.x + .w / 2 | floor')
  y=$(title_bar_window "$title" | jq -r '.y + .h / 2 | floor')
  requests=$(events "$log" move-requested)
  pointer_hold 1280 720 move "$x" "$y" press "$BTN_LEFT" -- "$@" mark moved hold release "$BTN_LEFT"
  await_lines "$log" move-requested "$((requests + 1))" 0.025
  pointer_step moved
}

"$UMBRIEL_FRACTIONAL_CLIENT" fill-a 480 300 > "$UMBRIEL_RUNTIME_DIR/fill-a.log" 2>&1 &
title_bar_wait_field fill-a floating false
"$UMBRIEL_SEAT_LOG_CLIENT" block-pan-csd move-on-press > "$UMBRIEL_RUNTIME_DIR/block-pan-csd.log" 2>&1 &
title_bar_wait_field block-pan-csd title_bar false
"$UMBRIEL_FRACTIONAL_CLIENT" fill-b 480 300 > "$UMBRIEL_RUNTIME_DIR/fill-b.log" 2>&1 &
title_bar_wait_field fill-b floating false
XDG_DECORATION=server "$UMBRIEL_FRACTIONAL_CLIENT" block-pan-ssd 480 300 > "$UMBRIEL_RUNTIME_DIR/block-pan-ssd.log" 2>&1 &
title_bar_wait_field block-pan-ssd title_bar true

# Client bar, along the strip toward its end: the strip follows the pointer and the window keeps its column.
"$UMBRIEL" msg column-focus-first > /dev/null
"$UMBRIEL" settle > /dev/null
before_x=$(field block-pan-csd x)
read -r x y < <(title_bar_window block-pan-csd | jq -r '"\(.x + .w / 2 | floor) \(.y + .h / 2 | floor)"')
csd_drag block-pan-csd move "$((x - 40))" "$y" move "$((x - 400))" "$((y + 30))"
if [[ $(field block-pan-csd column) != 1 ]] || (($(field block-pan-csd x) >= before_x)); then
  echo "a block_move client bar drag along the strip did not pan it: x $before_x -> $(title_bar_window block-pan-csd)"
  exit 1
fi
pointer_release
"$UMBRIEL" settle > /dev/null

# Umbriel's bar, along the strip toward its start.
"$UMBRIEL" msg column-focus-last > /dev/null
"$UMBRIEL" settle > /dev/null
before_x=$(field block-pan-ssd x)
read -r x y < <(title_bar_window block-pan-ssd | jq -r '"\(.x + .w / 2 | floor) \(.y - 14)"')
pointer_hold 1280 720 move "$x" "$y" press "$BTN_LEFT" move "$((x + 40))" "$y" move "$((x + 250))" "$y" \
  -- release "$BTN_LEFT"
if [[ $(field block-pan-ssd column) != 3 ]] || (($(field block-pan-ssd x) <= before_x)); then
  echo "a block_move server bar drag along the strip did not pan it: x $before_x -> $(title_bar_window block-pan-ssd)"
  exit 1
fi
pointer_release
"$UMBRIEL" settle > /dev/null

# Client bar, across the strip: the rule refuses the drag, the window stays in its column where it was, and the
# client's press and release stay paired.
"$UMBRIEL" msg column-focus-first > /dev/null
"$UMBRIEL" settle > /dev/null
readonly LOG="$UMBRIEL_RUNTIME_DIR/block-pan-csd.log"
before=$(title_bar_window block-pan-csd | jq -r '"\(.x) \(.y)"')
read -r x y < <(title_bar_window block-pan-csd | jq -r '"\(.x + .w / 2 | floor) \(.y + .h / 2 | floor)"')
csd_drag block-pan-csd move "$x" "$((y + 40))" move "$((x + 30))" "$((y + 150))"
pointer_release
"$UMBRIEL" settle > /dev/null
if [[ $(field block-pan-csd column) != 1 ]]; then
  echo "a block_move client bar drag across the strip lifted the window: $(title_bar_window block-pan-csd)"
  exit 1
fi
after=$(title_bar_window block-pan-csd | jq -r '"\(.x) \(.y)"')
if [[ $after != "$before" ]]; then
  echo "a refused block_move client bar drag moved the window: $before to $after"
  exit 1
fi
await_events "$LOG" "pointer-button code=$BTN_LEFT state=released" 1
pressed=$(events "$LOG" "pointer-button code=$BTN_LEFT state=pressed")
if [[ $pressed != 1 ]]; then
  echo "the client saw a refused drag release without its press: pressed=$pressed"
  exit 1
fi

sed -i "s/^block_move = true$/block_move = false/" "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null

# The same across-axis drag lifts the window now that the rule is off.
"$UMBRIEL" msg column-focus-first > /dev/null
"$UMBRIEL" settle > /dev/null
read -r x y < <(title_bar_window block-pan-csd | jq -r '"\(.x + .w / 2 | floor) \(.y + .h / 2 | floor)"')
csd_drag block-pan-csd move "$x" "$((y + 40))" move "$((x + 30))" "$((y + 150))"
if [[ $(field block-pan-csd column) != -1 ]]; then
  echo "the client bar drag across the strip did not lift the window after block_move = false: $(title_bar_window block-pan-csd)"
  exit 1
fi
pointer_release
"$UMBRIEL" settle > /dev/null

echo "block_move windows pan a scrolling strip along its axis and stay put across it"