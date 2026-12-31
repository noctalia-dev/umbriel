#!/usr/bin/env bash
# harness: outputs=1
# A held overview card at the screen edge along the workspace axis slides the workspace rows with drag edge scroll.
# Asserts: a short slide followed by a drop back on the active workspace leaves the rows resting on that workspace
# again, and a long slide carries the card to the far workspace, past the last preview.
set -euo pipefail

source "$UMBRIEL_HARNESS_LIB"

readonly BTN_LEFT=272
readonly OUTPUT_W=1280
readonly OUTPUT_H=720
# Card colours against the black overview background; workspace 3's window is red so its card is told apart.
readonly CARD='r > 0.08'
readonly RED='r > 0.3 && g < 0.1'

cat > "$UMBRIEL_CONFIG" <<EOF
[general]
xwayland = false
show_cheatsheet = false
autostart = []

[animation]
enabled = false

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[overview]
background_blur = false
shortcuts = false
zoom = 0.5

[output."HEADLESS-1"]
workspaces = 3
EOF
"$UMBRIEL" msg config-reload > /dev/null

# One window per workspace; the ones on 2 and 3 are the markers the slide brings into view.
for ws in 2 3 1; do
  "$UMBRIEL" msg workspace-switch --index "$ws" > /dev/null
  colour=$([[ $ws == 3 ]] && echo 800000 || echo 222222)
  foot --title="card-wsedge-$ws" -o "colors-dark.background=$colour" sh -c 'sleep 120' > /dev/null 2>&1 &
  await_window "card-wsedge-$ws"
done
"$UMBRIEL" settle

window_workspace() {
  local id
  id=$("$UMBRIEL" windows --json | jq -r '.[] | select(.title == "card-wsedge-1") | .workspace')
  "$UMBRIEL" workspaces --json | jq -r --arg id "$id" '.[] | select(.id == $id) | .index'
}

# Waits until pixels matching the predicate cover part of the region, sampled from live frames while the edge
# scroll runs.
await_card() {
  local frame=$UMBRIEL_RUNTIME_DIR/edge.png
  for _ in $(seq 200); do
    grim "$frame"
    (($("$UMBRIEL_PIXEL_PROBE" "$frame" count "$1" "$2") > 0)) && return 0
  done
  return 1
}

windows=$("$UMBRIEL" windows --json)
start_x=$(jq -r '.[] | select(.title == "card-wsedge-1") | (.x + .w / 2 | round)' <<< "$windows")
start_y=$(jq -r '.[] | select(.title == "card-wsedge-1") | (.y + .h / 2 | round)' <<< "$windows")
# The active preview sits at (320,180) at half scale; rows step 396 px along Y.
press_x=$((320 + start_x / 2))
press_y=$((180 + start_y / 2))

"$UMBRIEL_POINTER_CLIENT" "$OUTPUT_W" "$OUTPUT_H" move 640 360
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle
grim "$UMBRIEL_RUNTIME_DIR/before.png"

# Short slide: workspace 2's card rises into the gap below the active preview, then the card drops back on workspace
# 1, which still covers y=200 at any offset reached here.
pointer_hold "$OUTPUT_W" "$OUTPUT_H" \
  move "$press_x" "$press_y" press "$BTN_LEFT" move $((press_x + 30)) "$press_y" \
  -- move 1000 719 mark short hold move 1000 200 release "$BTN_LEFT"
pointer_step short
await_card "$CARD" 20x10+630+556 || {
  echo "the bottom edge did not slide the workspace rows"
  exit 1
}
pointer_release
"$UMBRIEL" settle

[[ $(window_workspace) == 1 ]] || {
  echo "the short slide's drop left workspace 1: $(window_workspace)"
  exit 1
}
grim "$UMBRIEL_RUNTIME_DIR/after.png"
read -r _ changed < <("$UMBRIEL_PIXEL_PROBE" "$UMBRIEL_RUNTIME_DIR/after.png" diff "$UMBRIEL_RUNTIME_DIR/before.png" 640x720+0+0)
((changed == 0)) || {
  echo "the rows did not settle back on workspace 1 after the drop: $changed pixels differ"
  exit 1
}

# Long slide: hold until workspace 3's card reaches the middle of the screen, which puts the pointer past the last
# preview, then drop there.
pointer_hold "$OUTPUT_W" "$OUTPUT_H" \
  move "$press_x" "$press_y" press "$BTN_LEFT" move $((press_x + 30)) "$press_y" \
  -- move 1000 719 mark long hold release "$BTN_LEFT"
pointer_step long
await_card "$RED" 20x20+630+350 || {
  echo "the bottom edge did not slide the rows to workspace 3"
  exit 1
}
pointer_release
"$UMBRIEL" settle

[[ $(window_workspace) == 3 ]] || {
  echo "the long slide did not drop on workspace 3: $(window_workspace)"
  exit 1
}

echo "edge scroll slid the workspace rows, settled them after a drop on workspace 1, and carried the card to 3"

# Horizontal rows on a scaled, offset output. At 0.75 zoom the left margin is 80 px.
# x=100 keeps the pointer inside the first preview even when the filmstrip reaches its limit.
"$UMBRIEL" msg overview-close > /dev/null
sed -i 's/^zoom = .*/zoom = 0.75/' "$UMBRIEL_CONFIG"
cat >> "$UMBRIEL_CONFIG" <<'EOF'
workspace_axis = "horizontal"
mode = "800x1200"
scale = 1.25
position = [-96, 120]

[layout.scrolling]
default_extent_fraction = 1.0
center_focused = "never"

[input.drag_edge_scroll]
trigger_zone = 240
delay_ms = 400
max_speed = 2100.0
EOF
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL_LAYER_CLIENT" HEADLESS-1 240 > "$UMBRIEL_RUNTIME_DIR/panel.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/panel.log" ready 1 0.025
"$UMBRIEL" settle
"$UMBRIEL" outputs --json | jq -e '.[0] | .position == {x:-96,y:120} and .usable_area == {x:-96,y:360,width:640,height:720}' > /dev/null

# Make workspace 1 tall enough to keep scrolling after the filmstrip reaches its left limit.
"$UMBRIEL" msg workspace-switch --index 1 > /dev/null
for n in 1 2 3 4; do
  colour=0xFF0000FF
  if [[ $n == 1 ]]; then colour=0xFF00FF00; fi
  FILL_COLOR=$colour "$UMBRIEL_UNMAP_CLIENT" "edge-$n" 500 500 > /dev/null 2>&1 &
  await_window "edge-$n"
done
"$UMBRIEL" msg column-focus-first > /dev/null
"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle
strip_y() { window_by_title edge-1 | jq -er .y; }
origin=$(strip_y)
read -r x y < <(window_by_title card-wsedge-2 | jq -r '[(80+(.x+96+.w/2)*0.75|round),(120+(.y-120+.h/2)*0.75|round)] | @tsv')
# real time: hold at the panel boundary longer than the edge timer delay to catch unwanted restarts.
pointer_hold 640 960 move "$x" "$y" press "$BTN_LEFT" move $((x + 30)) "$y" \
  -- move 100 791 mark corner hold move 100 959 mark deep hold \
  move 320 241 mark away hold pause 600 mark rested hold move 320 0 mark top hold \
  move 639 480 mark right hold move 320 480 release "$BTN_LEFT"
pointer_step corner

# The green preview reaches the centre from the left while its strip pans vertically.
# Going from 168 px to 0 px off the bottom should be about 11 times faster. Require a ratio
# above 4 to catch a linear ramp or a restarted delay, allowing for scheduling jitter.
green='g > 0.8 && r < 0.1'
await_card "$green" 20x750+550+350 || { echo "workspace 1 never entered the centre"; exit 1; }
during=$(strip_y)
(( origin - during > 20 )) || { echo "the strip stood still while the filmstrip moved"; exit 1; }
await_card "$green" 20x750+665+350 || { echo 'left edge never centred workspace 1'; exit 1; }
await_strip() {
  for _ in $(seq 240); do
    pos=$(strip_y)
    if (( ($1 - pos) * $2 >= $3 )); then return 0; fi
    sleep 0.025
  done
  echo "strip from $1 never moved $3 px in direction $2, ended at $pos"
  exit 1
}
await_strip "$origin" 1 30
start=$pos
t0=${EPOCHREALTIME/[.,]/}
await_strip "$start" 1 75
t1=${EPOCHREALTIME/[.,]/}
middle=$pos
pointer_step deep
await_strip "$middle" 1 300
t2=${EPOCHREALTIME/[.,]/}
awk -v slow_px="$((start - middle))" -v fast_px="$((middle - pos))" \
    -v slow_us="$((t1 - t0))" -v fast_us="$((t2 - t1))" 'BEGIN {
  slow = slow_px * 1000000 / slow_us
  fast = fast_px * 1000000 / fast_us
  print "strip speeds", slow, fast
  exit !(fast > 4 * slow)
}'

# At the usable area's top there is no output edge. Moving onto the panel at the real top reverses the strip.
pointer_step away
stopped=$(strip_y)
await_card 'b > 0.8 && g < 0.1' 20x150+390+825 || { echo "the next card never slid into view"; exit 1; }
pointer_step rested
[[ $(strip_y) == "$stopped" ]] || { echo 'the strip scrolled at the panel boundary'; exit 1; }
pointer_step top
await_strip "$stopped" -1 150
pointer_step right
await_card "$RED" 20x750+390+350 || { echo 'right edge never brought workspace 3 into view'; exit 1; }
pointer_release
echo "horizontal rows and the hovered strip moved independently at the output edges"
