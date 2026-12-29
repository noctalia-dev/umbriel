#!/usr/bin/env bash
# harness: outputs=2
# A title bar drag that crosses onto the neighboring output before it commits to a pan still pans the grabbed tile's
# strip, and leaves the strip of the output under the pointer alone.
set -euo pipefail
source "$(dirname "$UMBRIEL_HARNESS_LIB")/title_bar.sh"
title_bar_config
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[layout]
mode = "scrolling"
[layout.scrolling]
default_extent_fraction = 0.5
title_bar_pan = true
[input.focus]
follows_mouse = "off"
[output.HEADLESS-1]
position = [0, 0]
[output.HEADLESS-2]
position = [1280, 0]
[[window_rule]]
match.title = "^pan-neighbor-"
default_output = "HEADLESS-1"
[[window_rule]]
match.title = "^pan-grabbed-"
default_output = "HEADLESS-2"
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

readonly BTN_LEFT=272

field() {
  title_bar_window "$1" | jq -r --arg field "$2" '.[$field]'
}

# Three columns per output, so both strips can pan toward their end.
for name in a b c; do
  for side in neighbor grabbed; do
    env XDG_DECORATION=server "$UMBRIEL_FRACTIONAL_CLIENT" "pan-$side-$name" 480 300 \
      > "$UMBRIEL_RUNTIME_DIR/pan-$side-$name.log" 2>&1 &
    title_bar_wait_field "pan-$side-$name" title_bar true
  done
done
title_bar_wait_field pan-neighbor-c output HEADLESS-1
title_bar_wait_field pan-grabbed-c output HEADLESS-2
# Both strips start at their first column.
"$UMBRIEL" msg output-focus-left > /dev/null
"$UMBRIEL" msg column-focus-first > /dev/null
"$UMBRIEL" msg output-focus-right > /dev/null
"$UMBRIEL" msg column-focus-first > /dev/null
"$UMBRIEL" settle > /dev/null

# Press the first tile's bar just right of the output boundary; the first motion lands left of it, past the threshold.
grabbed_x=$(field pan-grabbed-a x)
neighbor_x=$(field pan-neighbor-a x)
read -r x y < <(title_bar_window pan-grabbed-a | jq -r '"\(.x + 40) \(.y - 14)"')
pointer_hold 2560 720 move "$x" "$y" press "$BTN_LEFT" move 1270 "$y" move 1000 "$((y + 20))" -- release "$BTN_LEFT"
if [[ $(field pan-grabbed-a column) != 0 ]] || (($(field pan-grabbed-a x) >= grabbed_x)); then
  echo "the grabbed tile's strip did not pan: x $grabbed_x -> $(title_bar_window pan-grabbed-a)"
  exit 1
fi
if [[ $(field pan-neighbor-a x) != "$neighbor_x" ]]; then
  echo "the strip under the pointer panned instead: x $neighbor_x -> $(title_bar_window pan-neighbor-a)"
  exit 1
fi
pointer_release
"$UMBRIEL" settle > /dev/null
if [[ $(field pan-grabbed-a output) != HEADLESS-2 ]] || [[ $(field pan-grabbed-a column) != 0 ]]; then
  echo "the pan moved the grabbed tile: $(title_bar_window pan-grabbed-a)"
  exit 1
fi

echo "a title bar pan that crosses outputs before committing pans the grabbed tile's strip"
