#!/usr/bin/env bash
# Actions that come in pairs or directions each reach their own transition within a workspace: focus, moves, swaps,
# consuming, tabs, sizes, strip scrolling, master count and scratchpad steps.
set -euo pipefail

source "$UMBRIEL_REPO/tests/harness/action_pairs_lib.sh"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'

[animation]
enabled = false

[layout.scrolling]
default_extent_fraction = 0.25
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

# Columns divided by "|", their rows by ",".
strip() {
  windows '[.[] | select(.column >= 0)] | group_by(.column) | map(sort_by(.row) | map(.title) | join(","))
    | join(" | ")'
}

spawn a b c
focus b
expect strip "a | b | c" "start"

reaches focused_window window-focus-left a focus b
reaches focused_window window-focus-right c focus b
reaches focused_window window-focus-or-output-left a focus b
reaches focused_window window-focus-or-output-right c focus b
reaches focused_window window-focus-next c focus b
reaches focused_window window-focus-previous a focus b
reaches focused_window column-focus-first a focus b
reaches focused_window column-focus-last c focus b

reaches strip column-move-left "b | a | c" run column-move-right
reaches strip column-move-right "a | c | b" run column-move-left
reaches strip column-move-to-first "b | a | c" run column-move-right
reaches strip column-move-to-last "a | c | b" run column-move-left
reaches strip window-move-or-output-left "b | a | c" run column-move-right
reaches strip window-move-or-output-right "a | c | b" run column-move-left
reaches strip window-swap-next "a | c | b" run column-move-left
reaches strip window-swap-previous "b | a | c" run column-move-right
reaches strip window-swap-left "b | a | c" run column-move-right
reaches strip window-swap-right "a | c | b" run column-move-left
reaches strip window-move-left "a,b | c" run window-consume-or-expel-right
reaches strip window-move-right "a | c,b" run window-consume-or-expel-left
reaches strip window-consume-left "a,b | c" run window-consume-or-expel-right
reaches strip window-consume-right "a | c,b" run window-consume-or-expel-left
reaches strip window-consume-or-expel-left "a,b | c" run window-consume-or-expel-right
reaches strip window-consume-or-expel-right "a | c,b" run window-consume-or-expel-left
expel() {
  focus "$1"
  run "$2"
  focus b
}
reaches strip window-consume-from-left "b,a | c" expel a window-consume-or-expel-left
reaches strip window-consume-from-right "a | b,c" expel c window-consume-or-expel-right

# Rows of one column.
run window-consume-left
focus c
run window-consume-left
focus b
expect strip "a,b,c" "stacking the column"
reaches focused_window window-focus-up a focus b
reaches focused_window window-focus-down c focus b
reaches focused_window window-focus-or-output-up a focus b
reaches focused_window window-focus-or-output-down c focus b
reaches focused_window window-focus-or-workspace-up a focus b
reaches focused_window window-focus-or-workspace-down c focus b
reaches strip window-move-up "b,a,c" run window-move-down
reaches strip window-move-down "a,c,b" run window-move-up
reaches strip window-move-or-output-up "b,a,c" run window-move-down
reaches strip window-move-or-output-down "a,c,b" run window-move-up
reaches strip window-move-or-workspace-up "b,a,c" run window-move-down
reaches strip window-move-or-workspace-down "a,c,b" run window-move-up
reaches strip window-swap-up "b,a,c" run window-swap-down
reaches strip window-swap-down "a,c,b" run window-swap-up

# Tabs of that column.
run column-toggle-tabbed
reaches focused_window column-focus-tab-next c focus b
reaches focused_window column-focus-tab-previous a focus b
reaches strip column-move-tab-next "a,c,b" run column-move-tab-previous
reaches strip column-move-tab-previous "b,a,c" run column-move-tab-next
size() { windows --arg axis "$1" '.[] | select(.title == "b") | .[$axis]'; }
run column-hide-tab-bar
bare=$(size h)
run column-show-tab-bar
barred=$(size h)
run column-hide-tab-bar
if ((barred >= bare)) || [[ $(size h) != "$bare" ]]; then
  echo "showing and hiding the tab bar gave the tab $barred and $(size h) of $bare pixels"
  exit 1
fi
run column-toggle-tabbed

# How many pixels <action> adds to the window along <axis>.
resizes() {
  local axis=$1 action=$2 before
  before=$(size "$axis")
  run "$action"
  echo $(($(size "$axis") - before))
}
grows() { (($(resizes "$@") > 0)) || { echo "$2 did not grow the window"; exit 1; }; }
shrinks() { (($(resizes "$@") < 0)) || { echo "$2 did not shrink the window"; exit 1; }; }
run window-set-primary-extent 0.4
grows w window-cycle-primary-extent
run window-set-primary-extent 0.6
shrinks w window-cycle-primary-extent-back
run window-set-secondary-extent 0.4
grows h window-cycle-secondary-extent
run window-set-secondary-extent 0.6
shrinks h window-cycle-secondary-extent-back

# A floating window grows at the named edge only.
run window-toggle-floating
run window-move-to top_left 400 200
growth() {
  local x y w h
  read -r x y w h <<< "$box"
  windows --argjson x "$x" --argjson y "$y" --argjson w "$w" --argjson h "$h" '.[] | select(.title == "b")
    | [if .x < $x then "left" else empty end, if .x + .w > $x + $w then "right" else empty end,
       if .y < $y then "up" else empty end, if .y + .h > $y + $h then "down" else empty end] | join(" ")'
}
for edge in width-left width-right height-up height-down; do
  box=$(windows '.[] | select(.title == "b") | "\(.x) \(.y) \(.w) \(.h)"')
  run "window-modify-$edge" 0.1
  expect growth "${edge#*-}" "window-modify-$edge"
done
run window-toggle-floating

# The strip scrolls under the pointer output, whichever way it runs.
run workspace-set-layout dwindle
run workspace-set-layout scrolling
for title in a b c; do
  focus "$title"
  run window-set-primary-extent 0.8
done
if [[ $(windows '[.[].column] | unique | length') != 3 ]]; then
  echo "expected three columns to scroll, got $(strip)"
  exit 1
fi
focus "$(windows '.[] | select(.column == 1) | .title')"
position() { windows '.[] | select(.title == "a") | .x'; }
for pair in "right left" "down up"; do
  read -r forward back <<< "$pair"
  start=$(position)
  run "layout-scroll-$forward"
  (($(position) < start)) || { echo "layout-scroll-$forward did not scroll towards the end"; exit 1; }
  run "layout-scroll-$back"
  expect position "$start" "layout-scroll-$back"
done

# Windows in the master area.
run workspace-set-layout master
masters() { windows '(map(.x) | min) as $left | map(select(.x == $left)) | length'; }
reaches masters layout-master-count-increase 2 run layout-master-count-decrease
run layout-master-count-increase
reaches masters layout-master-count-decrease 1 run layout-master-count-increase

# One scratchpad window at a time. Visiting them in the order they joined, b is between a and c.
for title in a b c; do
  focus "$title"
  run window-move-to-scratchpad
done
on_show() { windows '[.[] | select(.visible) | .title] | join(" ")'; }
run scratchpad-window-show-next
while [[ $(on_show) != b ]]; do
  run scratchpad-window-show-next
done
reaches on_show scratchpad-window-show-next c focus b
reaches on_show scratchpad-window-show-previous a focus b
run scratchpad-window-cycle
expect on_show "" "scratchpad-window-cycle"
run scratchpad-window-cycle
expect on_show c "scratchpad-window-cycle"
focus b
run scratchpad-window-cycle-previous
expect on_show "" "scratchpad-window-cycle-previous"
run scratchpad-window-cycle-previous
expect on_show a "scratchpad-window-cycle-previous"

echo "every paired window action reached its own transition"
