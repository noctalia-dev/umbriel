#!/usr/bin/env bash
# While an edge drag grows a tile from its top-left corner, the frame its slow client last drew stays against the
# right and bottom edges, which do not move.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CFG'

[animation]
enabled = false

[input]
tiled_edge_resize = true

[layout.scrolling]
center_underfull_strip = false
default_extent_fraction = 0.4
CFG
"$UMBRIEL" msg config-reload > /dev/null

readonly RED='r > 0.9 && g < 0.1 && b < 0.1'
readonly FRAME="$UMBRIEL_RUNTIME_DIR/stale-frame.png"
fifo="$UMBRIEL_RUNTIME_DIR/stale-control"
mkfifo "$fifo"
exec {control_fd}<>"$fifo"

foot --title=left sh -c 'sleep 120' > /dev/null 2>&1 &
await_window left
foot --title=above sh -c 'sleep 120' > /dev/null 2>&1 &
await_window above
FILL_COLOR=0xFFFF0000 RESIZE_FILL_COLOR=0xFFFF0000 RESIZE_ON_STDIN=1 \
  "$UMBRIEL_UNMAP_CLIENT" stale 400 300 < "$fifo" > "$UMBRIEL_RUNTIME_DIR/stale.log" 2>&1 &
await_window stale
"$UMBRIEL" msg window-consume-left > /dev/null
# The client draws only on request: let it draw its slot below `above` before the drag.
await_lines "$UMBRIEL_RUNTIME_DIR/stale.log" 'resize-pending' 2 0.025
echo r >&"$control_fd"
await_lines "$UMBRIEL_RUNTIME_DIR/stale.log" 'resized' 1 0.025
"$UMBRIEL" settle > /dev/null

grim "$FRAME"
read -r x y w h < <("$UMBRIEL_PIXEL_PROBE" "$FRAME" bbox "$RED")
corner_x=$((x - 3))
corner_y=$((y - 3))
pointer_hold 1280 720 move "$corner_x" "$corner_y" press 272 move $((corner_x - 60)) $((corner_y - 50)) \
  move $((corner_x - 120)) $((corner_y - 100)) -- release 272
await_lines "$UMBRIEL_RUNTIME_DIR/stale.log" "resize-pending $((w + 120))x$((h + 100))" 1 0.025
grim "$FRAME"
read -r held_x held_y held_w held_h < <("$UMBRIEL_PIXEL_PROBE" "$FRAME" bbox "$RED")
pointer_release

if [[ "$held_x $held_y $held_w $held_h" != "$x $y $w $h" ]]; then
  echo "a frame drawn at $x,$y ${w}x$h showed at $held_x,$held_y ${held_w}x$held_h while its top-left corner grew"
  exit 1
fi
