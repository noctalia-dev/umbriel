#!/usr/bin/env bash
# A floating window tapers into the rectangle supplied by the shell (foreign-toplevel set_rectangle).
# Without a rectangle, or once the panel is gone, it shrinks toward the bottom center of the usable area.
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
# At halfway the upper edge still spans much of the original window. The lower edge should already be
# narrower and closer to the target at (130, 680). A rigid rectangle cannot satisfy both cross sections.
expect_taper() {
  local top width bottom neck
  grim "$SHOT"
  read -r top _ width _ <<< "$("$UMBRIEL_PIXEL_PROBE" "$SHOT" bbox 'r>0.1&&g<0.08&&b<0.08' 1280x1+0+350)"
  read -r bottom _ neck _ <<< "$("$UMBRIEL_PIXEL_PROBE" "$SHOT" bbox 'r>0.1&&g<0.08&&b<0.08' 1280x1+0+610)"
  if (( width < 360 || neck < 60 || neck >= width * 2 / 3 || bottom >= top || bottom + neck / 2 > 300 )); then
    echo "$1: expected taper toward bottom target, got upper [$top $width], lower [$bottom $neck]"
    exit 1
  fi
}
expect_side_taper() {
  local near neck far height
  grim "$SHOT"
  read -r _ near _ neck <<< "$("$UMBRIEL_PIXEL_PROBE" "$SHOT" bbox 'r>0.1&&g<0.08&&b<0.08' 1x720+120+0)"
  read -r _ far _ height <<< "$("$UMBRIEL_PIXEL_PROBE" "$SHOT" bbox 'r>0.1&&g<0.08&&b<0.08' 1x720+640+0)"
  if (( height < 240 || neck < 40 || neck >= height * 2 / 3 || near >= far || near + neck / 2 > 215 )); then
    echo "$1: expected taper toward left target, got left [$near $neck], right [$far $height]"
    exit 1
  fi
}
rectangle() {
  echo "rectangle $1 minimize $2" >&"$layer_fd"
  await_lines "$LAYER_LOG" "done $1" 1
}
minimize_and_restore() {
  local description=$1
  shift
  "$UMBRIEL" msg window-minimize > /dev/null
  "$UMBRIEL" clock-advance 1000
  "$@" "$description: minimizing"
  "$UMBRIEL" clock-advance 2000
  "$UMBRIEL" msg window-restore-minimized > /dev/null
  "$UMBRIEL" clock-advance 1000
  "$@" "$description: restoring"
  "$UMBRIEL" clock-advance 2000
  expect_drawn 340 160 600 400 "$description: restored"
}

expect_drawn 340 160 600 400 "at rest"

# The target [100 10 60 60] is [100 650 60 60] on the output.
rectangle set "100 10 60 60"
minimize_and_restore "rectangle" expect_taper

# Reversing in flight must preserve the current shape until the clock advances again.
"$UMBRIEL" msg window-minimize > /dev/null
"$UMBRIEL" clock-advance 1000
"$UMBRIEL" msg window-restore-minimized > /dev/null
expect_taper "reversing"
"$UMBRIEL" clock-advance 2000
expect_drawn 340 160 600 400 "reversed"

# An empty rectangle withdraws the hint: halfway to scale 0.5 about the usable area's bottom center (640, 640).
rectangle unset "0 0 0 0"
minimize_and_restore "withdrawn" expect_drawn 415 280 450 300

# The panel goes mid-fade: this fade keeps its target, the restore has none to use.
rectangle again "100 10 60 60"
"$UMBRIEL" msg window-minimize > /dev/null
"$UMBRIEL" clock-advance 500
kill "$LAYER_PID"
wait "$LAYER_PID" 2> /dev/null || true
"$UMBRIEL" clock-advance 500
expect_taper "panel gone: minimizing"
"$UMBRIEL" clock-advance 2000
"$UMBRIEL" msg window-restore-minimized > /dev/null
"$UMBRIEL" clock-advance 1000
expect_drawn 415 300 450 300 "panel gone: restoring"
"$UMBRIEL" clock-advance 2000
expect_drawn 340 160 600 400 "panel gone: restored"

# A panel on the left pulls the left edge in first, toward the target at (40, 130).
LAYER_CONTROL=1 "$LAYER" HEADLESS-1 80 exclusive-edge=left < "$UMBRIEL_RUNTIME_DIR/layer.fifo" >> "$LAYER_LOG" 2>&1 &
await_lines "$LAYER_LOG" ready 2
rectangle side "10 100 60 60"
minimize_and_restore "side" expect_side_taper

# Quit while a panel still holds a rectangle for the window. The harness asserts that the compositor exits cleanly.
# IPC stops before the process exits, so wait for the process: the harness treats one still alive as running.
compositor_pid=$(< "$UMBRIEL_RUNTIME_DIR/instance.pgid")
"$UMBRIEL" msg session-quit skip-confirmation > /dev/null 2>&1 || true
for _ in $(seq 400); do
  kill -0 "$compositor_pid" 2> /dev/null || exit 0
  sleep 0.025
done
echo "compositor did not exit after session-quit"
exit 1
