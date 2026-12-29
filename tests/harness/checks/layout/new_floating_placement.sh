#!/usr/bin/env bash
# On-map floating placement uses the destination workspace policy and avoids floating peers in remaining mode.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[animation]
enabled = false
[layout]
gap = 0
new_floating_placement = "remaining"
[appearance]
border_width = 0
outer_border_width = 0
[appearance.title_bar]
mode = "off"

[[window_rule]]
match.title = "^underlay$"
default_scrolling_extent = 0.5

[[window_rule]]
match.title = "^float-"
default_floating = true

[[window_rule]]
match.title = "^float-cursor-resized$"
default_floating_size_px = { width = 300, height = 200 }

[[workspace]]
index = 2
layout.mode = "dwindle"
layout.new_floating_placement = "cursor"
layout.struts.left = -100
layout.struts.top = 40

[[workspace]]
index = 3
layout.mode = "master"
layout.new_floating_placement = "center"

[[workspace]]
index = 4
layout.mode = "stacking"
layout.new_floating_placement = "random"
layout.struts.left = 600
CONFIG

msg() { "$UMBRIEL" msg "$@" > /dev/null; }
spawn() {
  "$UMBRIEL_UNMAP_CLIENT" "$1" 240 160 > "$UMBRIEL_RUNTIME_DIR/$1.log" 2>&1 &
  await_window "$1"
  "$UMBRIEL" settle > /dev/null
}
assert_window() {
  local state
  state=$(window_by_title "$1")
  if ! jq -e "$2" <<< "$state" > /dev/null; then
    echo "$1: expected $2, got $state"
    return 1
  fi
}
workspace() { msg workspace-switch --index "$1" --output HEADLESS-1; }

msg config-reload
"$UMBRIEL_FRACTIONAL_CLIENT" underlay 1280 720 > "$UMBRIEL_RUNTIME_DIR/underlay.log" 2>&1 &
await_window underlay
"$UMBRIEL" settle > /dev/null
assert_window underlay '(.floating | not) and .x == 320 and .y == 0 and .w == 640 and .h == 720'
spawn float-first
assert_window float-first '.floating and .x == 520 and .y == 280 and .w == 240 and .h == 160'
spawn float-second
assert_window float-second '
  .floating and (.x >= 0 and .y >= 0 and .x + .w <= 1280 and .y + .h <= 720)
    and (.x + .w <= 520 or .y + .h <= 280 or .x >= 760 or .y >= 440)
'
# A pinned window stays visible, so remaining mode avoids it too.
msg window-toggle-pinned
spawn float-third
read -r pinned_x pinned_y < <(window_by_title float-second | jq -r '"\(.x) \(.y)"')
assert_window float-second .pinned
assert_window float-third "(.x + .w <= $pinned_x or .y + .h <= $pinned_y or .x >= $pinned_x + 240 or .y >= $pinned_y + 160)"

workspace 2
"$UMBRIEL_POINTER_CLIENT" 1280 720 move 200 180 > /dev/null
mkfifo "$UMBRIEL_RUNTIME_DIR/remap"
exec {control_fd}<>"$UMBRIEL_RUNTIME_DIR/remap"
REMAP_ON_STDIN=1 TITLE_AFTER_MAP=float-cursor-resized RESIZE_FILL_COLOR=0xFF0000FF "$UMBRIEL_UNMAP_CLIENT" float-cursor 240 160 <&"$control_fd" > "$UMBRIEL_RUNTIME_DIR/cursor.log" 2>&1 &
await_window float-cursor
"$UMBRIEL" settle > /dev/null
assert_window float-cursor '.floating and .x == 80 and .y == 100 and .w == 240 and .h == 160'

# A late default_floating_size rule resizes a remembered float in place instead of recentering it.
printf t >&"$control_fd"
await_window float-cursor-resized
for _ in $(seq 100); do
  window_by_title float-cursor-resized | jq -e '.w == 300 and .h == 200' > /dev/null && break
  sleep 0.025
done
"$UMBRIEL" settle > /dev/null
assert_window float-cursor-resized '.floating and .x == 80 and .y == 100 and .w == 300 and .h == 200'

msg window-close "$(window_by_title float-cursor-resized | jq -r .id)"
await_window_closed float-cursor-resized
"$UMBRIEL_POINTER_CLIENT" 1280 720 move 900 450 > /dev/null
printf r >&"$control_fd"
await_window float-cursor
"$UMBRIEL" settle > /dev/null
assert_window float-cursor '.x == 750 and .y == 350 and .w == 300 and .h == 200'

"$UMBRIEL_POINTER_CLIENT" 1280 720 move 5 5 > /dev/null
spawn float-edge
assert_window float-edge '.x == 0 and .y == 40'

workspace 3
spawn float-center
spawn float-center-next
assert_window float-center '.floating and .x == 520 and .y == 280'
assert_window float-center-next '.floating and .x == 520 and .y == 280 and .w == 240 and .h == 160'

workspace 4
# Stacking floats an unruled client. Bound every random origin without assuming a particular sample.
for i in 1 2 3; do
  spawn "random-$i"
  assert_window "random-$i" '
    .floating and .w == 240 and .h == 160
      and (.x >= 600 and .y >= 0 and .x + .w <= 1280 and .y + .h <= 720)
  '
done
echo "floating placement follows the workspace policy across scrolling, dwindle, master and stacking"
