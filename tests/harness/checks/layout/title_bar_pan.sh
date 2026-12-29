#!/usr/bin/env bash
# With title_bar_pan, a tile's title bar drag that starts along the scrolling axis pans the strip and leaves the window
# in its column, for the client's own bar (an xdg_toplevel.move request) and Umbriel's. A drag that starts across the
# axis lifts the window out, a click right after a pan is no double-click, and the axis follows the strip when it turns
# vertical.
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
match.title = "^pan-csd-"
title_bar = "off"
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

for name in a b c; do
  "$UMBRIEL_SEAT_LOG_CLIENT" "pan-csd-$name" move-on-press > "$UMBRIEL_RUNTIME_DIR/pan-csd-$name.log" 2>&1 &
  title_bar_wait_field "pan-csd-$name" title_bar false
done
env XDG_DECORATION=server "$UMBRIEL_FRACTIONAL_CLIENT" pan-ssd 480 300 > "$UMBRIEL_RUNTIME_DIR/pan-ssd.log" 2>&1 &
title_bar_wait_field pan-ssd title_bar true

# Client bar, along the strip toward its end: the strip follows the pointer while the tile keeps its column. The
# second column sits right of center, so the whole drag stays on the output.
"$UMBRIEL" msg column-focus-first > /dev/null
"$UMBRIEL" settle > /dev/null
before_x=$(field pan-csd-b x)
read -r x y < <(title_bar_window pan-csd-b | jq -r '"\(.x + .w / 2 | floor) \(.y + .h / 2 | floor)"')
csd_drag pan-csd-b move "$((x - 40))" "$y" move "$((x - 400))" "$((y + 30))"
if [[ $(field pan-csd-b column) != 1 ]] || (($(field pan-csd-b x) >= before_x)); then
  echo "client bar drag along the strip did not pan it: x $before_x -> $(title_bar_window pan-csd-b)"
  exit 1
fi
pointer_release
"$UMBRIEL" settle > /dev/null
order=$("$UMBRIEL" windows --json | jq -r 'sort_by(.column) | map(.title) | join(" ")')
if [[ $order != "pan-csd-a pan-csd-b pan-csd-c pan-ssd" ]] || (($(field pan-csd-b x) >= before_x)); then
  echo "the pan did not settle with the strip panned and its order intact: $order, b x $(field pan-csd-b x)"
  exit 1
fi

# Umbriel's bar, along the strip toward its start.
"$UMBRIEL" msg column-focus-last > /dev/null
"$UMBRIEL" settle > /dev/null
before_x=$(field pan-ssd x)
read -r x y < <(title_bar_window pan-ssd | jq -r '"\(.x + .w / 2 | floor) \(.y - 14)"')
pointer_hold 1280 720 move "$x" "$y" press "$BTN_LEFT" move "$((x + 40))" "$y" move "$((x + 250))" "$y" \
  -- release "$BTN_LEFT"
if [[ $(field pan-ssd column) != 3 ]] || (($(field pan-ssd x) <= before_x)); then
  echo "server bar drag along the strip did not pan it: x $before_x -> $(title_bar_window pan-ssd)"
  exit 1
fi
pointer_release
"$UMBRIEL" settle > /dev/null

# A short pan that returns near its start, then a quick click there: a pan arms no double-click, so no maximize.
"$UMBRIEL" msg column-focus-last > /dev/null
"$UMBRIEL" settle > /dev/null
read -r x y < <(title_bar_window pan-ssd | jq -r '"\(.x + .w / 2 | floor) \(.y - 14)"')
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$x" "$y" press "$BTN_LEFT" move "$((x + 40))" "$y" move "$((x + 3))" "$y" \
  release "$BTN_LEFT" click "$BTN_LEFT"
"$UMBRIEL" settle > /dev/null
if [[ $(field pan-ssd maximized) != false ]]; then
  echo "a click right after a title bar pan counted as a double-click: $(title_bar_window pan-ssd)"
  exit 1
fi

# Client bar, across the strip: the window leaves its column to be moved.
"$UMBRIEL" msg column-focus-first > /dev/null
"$UMBRIEL" settle > /dev/null
read -r x y < <(title_bar_window pan-csd-a | jq -r '"\(.x + .w / 2 | floor) \(.y + .h / 2 | floor)"')
csd_drag pan-csd-a move "$x" "$((y + 40))" move "$((x + 30))" "$((y + 150))"
if [[ $(field pan-csd-a column) != -1 ]]; then
  echo "client bar drag across the strip did not lift the window: $(title_bar_window pan-csd-a)"
  exit 1
fi
pointer_release
"$UMBRIEL" settle > /dev/null

# Workspaces side by side turn the strip vertical, and an upward drag on the second column pans it toward its end.
sed -i 's/^workspace_axis = "vertical"$/workspace_axis = "horizontal"/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg column-focus-first > /dev/null
"$UMBRIEL" settle > /dev/null
second=$("$UMBRIEL" windows --json | jq -r '[.[] | select(.column == 1)][0].title')
before_y=$(field "$second" y)
read -r x y < <(title_bar_window "$second" | jq -r '"\(.x + .w / 2 | floor) \(.y + .h / 2 | floor)"')
if [[ $second == pan-ssd ]]; then
  y=$((before_y - 14))
  pointer_hold 1280 720 move "$x" "$y" press "$BTN_LEFT" move "$x" "$((y - 40))" move "$((x + 30))" "$((y - 250))" \
    -- release "$BTN_LEFT"
else
  csd_drag "$second" move "$x" "$((y - 40))" move "$((x + 30))" "$((y - 250))"
fi
if [[ $(field "$second" column) != 1 ]] || (($(field "$second" y) >= before_y)); then
  echo "bar drag along the vertical strip did not pan it: y $before_y -> $(title_bar_window "$second")"
  exit 1
fi
pointer_release

echo "title bar drags pan the strip along its axis and move the window across it"
