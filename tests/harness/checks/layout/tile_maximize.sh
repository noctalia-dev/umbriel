#!/usr/bin/env bash
# Dwindle and Master maximize: the focused tile grows from its own box over the others, then fills the area inside the
# gaps. The others stay drawn underneath but are not visible over IPC. Restoring returns the same tile. Focusing another
# tile, opening one, moving the tile away, or switching layout ends the maximize. A covered tile asking to maximize
# itself is refused, and a covered tile going fullscreen shows above it. Maximize-to-edges covers the same way.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
readonly FRAME="$UMBRIEL_RUNTIME_DIR/tile-maximize.png"

capture_config
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[colors]
backdrop = "#FFFFFFFF"
[layout]
mode = "dwindle"
gap = 20
[output.HEADLESS-1]
workspaces = 2
[[window_rule]]
match.title = "^ruled$"
default_maximize = true
[[window_rule]]
match.title = "^quiet$"
default_maximize = true
default_focused = false
[[window_rule]]
match.title = "^quiet-edges$"
default_maximize_to_edges = true
default_focused = false
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

open() {
  FILL_COLOR=$2 FOLLOW_CONFIGURES=1 "$UMBRIEL_UNMAP_CLIENT" "$1" 400 300 > "$UMBRIEL_RUNTIME_DIR/$1.log" 2>&1 &
  await_window "$1"
}
focus() { "$UMBRIEL" msg window-focus "$(window_by_title "$1" | jq -r .id)" > /dev/null; }
box_of() { window_by_title "$1" | jq -c '[.x, .y, .w, .h]'; }
visible() { "$UMBRIEL" windows --json | jq -c '[.[] | select(.visible) | .title] | sort'; }
maximized() { "$UMBRIEL" windows --json | jq -c '[.[] | select(.maximized) | .title]'; }
focused() { "$UMBRIEL" windows --json | jq -r '.[] | select(.focused) | .title'; }
expect() {
  [[ $2 == "$3" ]] || { echo "$1: got $2, expected $3"; exit 1; }
}
toggle_maximize() {
  "$UMBRIEL" msg window-toggle-maximize > /dev/null
  "$UMBRIEL" settle
}

# The output is 1280x720: left takes the left half, top and bottom share the right half.
open left 0xFFFF0000
open top 0xFF00FF00
open bottom 0xFF0000FF

# Halfway through a 2000 ms linear motion, top has grown left and down from its own box while keeping its top right
# corner, and the tiles it is growing over still show where it has not reached yet.
for key in animation animation.windows_move animation.windows_resize; do
  "$UMBRIEL" config set "$key.curve" '"linear"' > /dev/null
  "$UMBRIEL" config set "$key.duration_ms" 2000 > /dev/null
done
"$UMBRIEL" config set animation.enabled true > /dev/null
focus top
"$UMBRIEL" settle
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" clock-advance 1 > /dev/null
"$UMBRIEL" clock-advance 999 > /dev/null
grim "$FRAME"
assert_region_rgb "$FRAME" 20x20+1220+30 0 255 0 "top keeps its top right corner"
assert_region_rgb "$FRAME" 20x20+450+30 0 255 0 "top grows left"
assert_region_rgb "$FRAME" 20x20+1000+450 0 255 0 "top grows down"
assert_region_rgb "$FRAME" 20x20+60+620 255 0 0 "left shows where top has not reached"
assert_region_rgb "$FRAME" 20x20+1000+640 0 0 255 "bottom shows where top has not reached"
"$UMBRIEL" clock-advance 3000 > /dev/null
"$UMBRIEL" settle
expect "visible windows once grown" "$(visible)" '["top"]'
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" clock-advance 1 > /dev/null
"$UMBRIEL" clock-advance 999 > /dev/null
grim "$FRAME"
assert_region_rgb "$FRAME" 20x20+60+620 255 0 0 "left shows again while top shrinks"
"$UMBRIEL" clock-advance 3000 > /dev/null
"$UMBRIEL" clock-resume > /dev/null
"$UMBRIEL" config unset --all > /dev/null
"$UMBRIEL" settle

focus left
"$UMBRIEL" settle
left_tile=$(box_of left)

toggle_maximize
expect "maximized box" "$(box_of left)" '[20,20,1240,680]'
expect "visible windows" "$(visible)" '["left"]'
grim "$FRAME"
assert_region_rgb "$FRAME" 20x20+1000+200 255 0 0 "left over the place of top"
assert_region_rgb "$FRAME" 20x20+1000+550 255 0 0 "left over the place of bottom"
assert_region_rgb "$FRAME" 4x4+2+360 255 255 255 "gap shows the backdrop"

toggle_maximize
expect "restored box" "$(box_of left)" "$left_tile"
expect "visible windows" "$(visible)" '["bottom","left","top"]'

toggle_maximize
"$UMBRIEL" msg window-focus-right > /dev/null
"$UMBRIEL" settle
expect "maximized windows after focus moved" "$(maximized)" '[]'
expect "visible windows after focus moved" "$(visible)" '["bottom","left","top"]'
[[ $(focused) != left ]] || { echo "focus stayed on left"; exit 1; }

focus left
toggle_maximize
open new 0xFFFFFF00
"$UMBRIEL" settle
expect "maximized windows after a window opened" "$(maximized)" '[]'
expect "visible windows after a window opened" "$(visible)" '["bottom","left","new","top"]'

focus new
toggle_maximize
"$UMBRIEL" msg window-move-to-workspace --index 2 > /dev/null
"$UMBRIEL" settle
expect "maximized windows after the move" "$(maximized)" '[]'
expect "visible windows after the move" "$(visible)" '["new"]'

"$UMBRIEL" msg workspace-switch --index 1 > /dev/null

# The surface commit's roundtrip returns once Umbriel has handled the request queued ahead of it.
readonly ASKER_LOG="$UMBRIEL_RUNTIME_DIR/asker.log"
mkfifo "$UMBRIEL_RUNTIME_DIR/asker-control"
exec {control_fd}<> "$UMBRIEL_RUNTIME_DIR/asker-control"
MAXIMIZE_ON_STDIN=1 FULLSCREEN_ON_STDIN=1 FILL_COLOR=0xFFFF00FF FOLLOW_CONFIGURES=1 "$UMBRIEL_UNMAP_CLIENT" asker 400 300 \
  <&"$control_fd" > "$ASKER_LOG" 2>&1 &
await_window asker
asker() {
  local committed
  committed=$(events "$ASKER_LOG" surface-committed)
  printf '%ss' "$1" >&"$control_fd"
  await_lines "$ASKER_LOG" surface-committed $((committed + 1))
  "$UMBRIEL" settle
}
focus left
toggle_maximize
asker m
expect "maximized windows after a covered tile's request" "$(maximized)" '["left"]'
expect "visible windows after a covered tile's request" "$(visible)" '["left"]'
expect "maximized box after a covered tile's request" "$(box_of left)" '[20,20,1240,680]'
asker f
expect "visible windows with a covered tile fullscreen" "$(visible)" '["asker"]'
expect "maximized windows with a covered tile fullscreen" "$(maximized)" '["left"]'
# Leaving that fullscreen puts the covered tile back under the maximized one, not above it.
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
"$UMBRIEL" settle
read -r asker_x asker_y asker_w asker_h < <(window_by_title asker | jq -r '"\(.x) \(.y) \(.w) \(.h)"')
grim "$FRAME"
assert_region_rgb "$FRAME" 10x10+$((asker_x + asker_w / 2))+$((asker_y + asker_h / 2)) 255 0 0 \
  "maximized left above the tile that left fullscreen"
expect "visible windows after the covered tile left fullscreen" "$(visible)" '["left"]'
toggle_maximize
expect "maximized windows" "$(maximized)" '[]'
expect "visible windows" "$(visible)" '["asker","bottom","left","top"]'

focus left
toggle_maximize
"$UMBRIEL" msg workspace-set-layout master > /dev/null
"$UMBRIEL" settle
expect "maximized windows after the layout switch" "$(maximized)" '[]'
expect "visible windows after the layout switch" "$(visible)" '["asker","bottom","left","top"]'

# Master maximizes the same way, from the master area or a stack.
for title in left top; do
  focus "$title"
  "$UMBRIEL" settle
  tile=$(box_of "$title")
  toggle_maximize
  expect "master: maximized box of $title" "$(box_of "$title")" '[20,20,1240,680]'
  expect "master: visible windows with $title maximized" "$(visible)" "[\"$title\"]"
  toggle_maximize
  expect "master: restored box of $title" "$(box_of "$title")" "$tile"
done
expect "master: visible windows" "$(visible)" '["asker","bottom","left","top"]'

# An opener with default_maximize next to a maximized stack tile asks for the whole area in its first configure.
focus top
toggle_maximize
LOG_CONFIGURES=1 FILL_COLOR=0xFF00FFFF FOLLOW_CONFIGURES=1 "$UMBRIEL_UNMAP_CLIENT" ruled 400 300 \
  > "$UMBRIEL_RUNTIME_DIR/ruled.log" 2>&1 &
await_window ruled
"$UMBRIEL" settle
expect "first configure of a maximized opener" "$(grep -m1 '^configured-size=' "$UMBRIEL_RUNTIME_DIR/ruled.log")" \
  "configured-size=1240x680"

# Unfloating a maximized window by id keeps its maximize while focus is on a float, which it does not cover.
focus bottom
"$UMBRIEL" msg window-toggle-floating > /dev/null
focus left
toggle_maximize
"$UMBRIEL" msg window-toggle-floating > /dev/null
focus bottom
"$UMBRIEL" msg window-toggle-floating "$(window_by_title left | jq -r .id)" > /dev/null
"$UMBRIEL" settle
expect "maximized windows after unfloating in the background" "$(maximized)" '["left"]'
expect "box after unfloating in the background" "$(box_of left)" '[20,20,1240,680]'

# A covered tile stays drawn under a translucent maximized tile but is not visible over IPC. Maximize-to-edges covers
# the same way, and directional focus ends it.
"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
FILL_COLOR=0x80800000 FOLLOW_CONFIGURES=1 "$UMBRIEL_UNMAP_CLIENT" glass 400 300 > "$UMBRIEL_RUNTIME_DIR/glass.log" 2>&1 &
await_window glass
focus glass
"$UMBRIEL" settle
read -r new_x new_y new_w new_h < <(window_by_title new | jq -r '"\(.x) \(.y) \(.w) \(.h)"')
toggle_maximize
expect "visible windows over a covered tile" "$(visible)" '["glass"]'
grim "$FRAME"
read -r red green blue <<< "$("$UMBRIEL_PIXEL_PROBE" "$FRAME" pixel $((new_x + new_w / 2)) $((new_y + new_h / 2)))"
((green > 100 && blue < 40)) || { echo "covered tile not drawn under the maximized tile: rgb=($red, $green, $blue)"; exit 1; }
toggle_maximize
"$UMBRIEL" msg window-toggle-maximize-to-edges > /dev/null
"$UMBRIEL" settle
expect "visible windows under an edges maximize" "$(visible)" '["glass"]'
"$UMBRIEL" msg window-focus-left > /dev/null
"$UMBRIEL" settle
expect "focus after directional focus" "$(window_by_title new | jq -c .focused)" true
expect "edges maximize after focus moved" "$(window_by_title glass | jq -c .maximized_to_edges)" false
expect "visible windows after focus moved" "$(visible)" '["glass","new"]'

# A maximize rule on a window opening without focus over a focused tile is refused, so its first configure asks for its
# tile, not the maximized size.
for title in quiet quiet-edges; do
  LOG_CONFIGURES=1 FOLLOW_CONFIGURES=1 "$UMBRIEL_UNMAP_CLIENT" "$title" 400 300 > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
  await_window "$title"
  "$UMBRIEL" settle
  first=$(grep -m1 '^configured-size=' "$UMBRIEL_RUNTIME_DIR/$title.log")
  [[ $first != configured-size=1240x680 && $first != configured-size=1280x720 ]] \
    || { echo "$title asked for a maximized first configure: $first"; exit 1; }
  expect "$title maximized" "$(window_by_title "$title" | jq -c '.maximized or .maximized_to_edges')" false
done

# A fullscreen tile covers the others the same way: they are not visible, and focusing one ends the fullscreen.
focus new
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
"$UMBRIEL" settle
expect "visible windows under a fullscreen tile" "$(visible)" '["new"]'
# Only an explicit focus ends it: a tile moved in, with focus following it, arrives under the fullscreen one.
"$UMBRIEL" msg workspace-switch --index 1 > /dev/null
open mover 0xFF00FFFF
"$UMBRIEL" msg window-move-to-workspace --index 2 > /dev/null
"$UMBRIEL" settle
expect "focus after a tile moved under the fullscreen tile" "$(window_by_title mover | jq -c .focused)" true
expect "fullscreen after a tile moved under it" "$(window_by_title new | jq -c .fullscreen)" true
focus new
"$UMBRIEL" msg window-focus-right > /dev/null
"$UMBRIEL" settle
expect "fullscreen after directional focus" "$(window_by_title new | jq -c .fullscreen)" false
expect "visible windows after focus left the fullscreen tile" "$(visible)" '["glass","mover","new","quiet","quiet-edges"]'

echo "dwindle and master maximize grow from the tile over drawn neighbours, restore, end on focus, arrival, move, or layout switch, refuse a covered tile's request, show a covered fullscreen and put it back under, size a maximized opener, survive unfloating in the background, keep covered tiles drawn, cover the same way to the edges, and size refused unfocused openers as tiles, and cover and end the same way for a fullscreen tile"
