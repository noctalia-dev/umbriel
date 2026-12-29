#!/usr/bin/env bash
# A minimizing window shrinks into the rectangle a dock set for it (foreign-toplevel set_rectangle) and a restore grows
# back out of it. Without a rectangle, or once the dock is gone, it goes to the bottom center of the output.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly LAYER="${UMBRIEL_LAYER_CLIENT:-./build-debug/tests/layer-client}"
readonly LAYER_LOG="$UMBRIEL_RUNTIME_DIR/layer.log"
readonly SHOT="$UMBRIEL_RUNTIME_DIR/minimize.png"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[layout]
mode = "stacking"

[animation.windows_minimize]
duration_ms = 2000
curve = "linear"
scale = 0.5

[colors]
backdrop = "#000000FF"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.title_bar]
mode = "off"

[appearance.shadow]
enabled = false

[[window_rule]]
match.title = "^minimize$"
default_position = { x = 340, y = 160, anchor = "top_left" }
EOF
"$UMBRIEL" msg config-reload > /dev/null

# An 80 px panel along the bottom edge: its surface starts at y = 640.
mkfifo "$UMBRIEL_RUNTIME_DIR/layer.fifo"
LAYER_CONTROL=1 "$LAYER" HEADLESS-1 80 exclusive-edge=bottom < "$UMBRIEL_RUNTIME_DIR/layer.fifo" > "$LAYER_LOG" 2>&1 &
readonly LAYER_PID=$!
exec {layer_fd}> "$UMBRIEL_RUNTIME_DIR/layer.fifo"
await_lines "$LAYER_LOG" ready 1

OPAQUE_BUFFER=1 FILL_COLOR=0xFFFF0000 "$CLIENT" minimize 600 400 > "$UMBRIEL_RUNTIME_DIR/client.log" 2>&1 &
await_window minimize
"$UMBRIEL" settle
"$UMBRIEL" clock-freeze

expect_drawn() {
  local x y w h
  grim "$SHOT"
  read -r x y w h <<< "$("$UMBRIEL_PIXEL_PROBE" "$SHOT" bbox 'r>0.1&&g<0.08&&b<0.08')"
  if (( x < $1 - 4 || x > $1 + 4 || y < $2 - 4 || y > $2 + 4 || w < $3 - 4 || w > $3 + 4 || h < $4 - 4 || h > $4 + 4 ))
  then
    echo "$5: drawn at [$x $y $w $h], expected [$1 $2 $3 $4]"
    exit 1
  fi
}
rectangle() {
  echo "rectangle $1 minimize $2" >&"$layer_fd"
  await_lines "$LAYER_LOG" "done $1" 1
}
minimize_and_restore() {
  "$UMBRIEL" msg window-minimize > /dev/null
  "$UMBRIEL" clock-advance 1000
  expect_drawn "$1" "$2" "$3" "$4" "$5: minimizing"
  "$UMBRIEL" clock-advance 2000
  "$UMBRIEL" msg window-restore-minimized > /dev/null
  "$UMBRIEL" clock-advance 1000
  expect_drawn "$1" "$2" "$3" "$4" "$5: restoring"
  "$UMBRIEL" clock-advance 2000
  expect_drawn 340 160 600 400 "$5: restored"
}

expect_drawn 340 160 600 400 "at rest"

# The icon [100 10 60 60] is [100 650 60 60] on the output. The window fits it at a tenth of its size, centered on
# (130, 680); halfway from (640, 360) that is 0.55 of its size centered on (385, 520).
rectangle set "100 10 60 60"
minimize_and_restore 220 410 330 220 "rectangle"

# An empty rectangle withdraws the hint: halfway to scale 0.5 about the usable area's bottom center (640, 640).
rectangle unset "0 0 0 0"
minimize_and_restore 415 280 450 300 "withdrawn"

# The panel goes mid-fade: this fade keeps its target, the restore has none to use.
rectangle again "100 10 60 60"
"$UMBRIEL" msg window-minimize > /dev/null
"$UMBRIEL" clock-advance 500
kill "$LAYER_PID"
wait "$LAYER_PID" 2> /dev/null || true
"$UMBRIEL" clock-advance 500
expect_drawn 220 410 330 220 "panel gone: minimizing"
"$UMBRIEL" clock-advance 2000
"$UMBRIEL" msg window-restore-minimized > /dev/null
"$UMBRIEL" clock-advance 1000
expect_drawn 415 300 450 300 "panel gone: restoring"
"$UMBRIEL" clock-advance 2000
expect_drawn 340 160 600 400 "panel gone: restored"

# Quit while a panel still holds a rectangle for the window: the window goes first and must leave nothing on the panel's
# surface. The harness asserts that the compositor exits cleanly.
LAYER_CONTROL=1 "$LAYER" HEADLESS-1 80 exclusive-edge=bottom < "$UMBRIEL_RUNTIME_DIR/layer.fifo" >> "$LAYER_LOG" 2>&1 &
await_lines "$LAYER_LOG" ready 2
rectangle quit "100 10 60 60"
# IPC stops before the process exits, so wait for the process: the harness treats one still alive as running.
compositor_pid=$(< "$UMBRIEL_RUNTIME_DIR/instance.pgid")
"$UMBRIEL" msg session-quit skip-confirmation > /dev/null 2>&1 || true
for _ in $(seq 400); do
  kill -0 "$compositor_pid" 2> /dev/null || exit 0
  sleep 0.025
done
echo "compositor did not exit after session-quit"
exit 1
