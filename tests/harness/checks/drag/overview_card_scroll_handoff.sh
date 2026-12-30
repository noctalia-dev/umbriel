#!/usr/bin/env bash
# A finger or wheel can take an edge's axis while the other axis keeps moving.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[animation]
enabled = false

[input.drag_edge_scroll]
delay_ms = 500
max_speed = 1000.0

[layout.scrolling]
default_extent_fraction = 0.5
center_focused = "never"

[overview]
background_blur = false
shortcuts = false
zoom = 0.5
scroll_factor_horizontal = 1.0
scroll_factor_vertical = 1.0

[output.HEADLESS-1]
workspaces = 2
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

for i in {1..8}; do
  FILL_COLOR=0xFF0000FF FOLLOW_CONFIGURES=1 "$UMBRIEL_UNMAP_CLIENT" "handoff-$i" > /dev/null 2>&1 &
  await_window "handoff-$i"
done
"$UMBRIEL" msg column-focus-first > /dev/null
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle

strip_x() { window_by_title handoff-8 | jq -er .x; }
await_scroll() {
  local x
  for _ in {1..150}; do
    x=$(strip_x)
    if (( x < $1 )); then
      echo "$x"
      return
    fi
    sleep 0.02
  done
  echo "expected strip x below $1, got $x" >&2
  return 1
}
row_y() {
  grim "$UMBRIEL_RUNTIME_DIR/row.png"
  "$UMBRIEL_PIXEL_PROBE" "$UMBRIEL_RUNTIME_DIR/row.png" bbox 'b > 0.6 && r < 0.1' | cut -d' ' -f2
}

# Eight half-width columns. Lift the first, wait for the edge to expose more
# than a column, then pull back in two strokes without leaving the edge.
# real time: these 600 ms holds exceed the 500 ms edge delay to expose unwanted restarts.
pointer_hold 1280 720 move 480 360 press 272 move 510 360 \
  -- move 1279 120 pause 600 mark band hold axis vertical 100 mark entered hold \
  axis-stop vertical move 1279 360 mark edge hold axis horizontal -80 mark pull hold \
  pause 600 mark still hold axis horizontal -80 mark farther hold \
  notch-horizontal 1 mark wheel hold axis horizontal -30 mark resumed hold \
  notch-horizontal 1 axis-stop horizontal mark restart hold \
  press 274 move 1279 374 mark middle hold pause 600 mark suspended hold \
  release 274 move 1279 360 mark again hold axis vertical 70 mark perpendicular hold \
  axis-stop vertical release 272

start=$(strip_x)
# Row 1 owns drops in the top margin, but only its actual preview can scroll.
pointer_step band
[[ $(strip_x) == "$start" ]] || { echo "drop-only band scrolled"; exit 1; }
pointer_step entered
await_scroll "$((start - 80))" > /dev/null
pointer_step edge
edge=$(await_scroll "$((start - 950))")
pointer_step pull
pull=$(strip_x)
pointer_step still
still=$(strip_x)
pointer_step farther
farther=$(strip_x)
echo "strip x: start $start edge $edge pull $pull still $still farther $farther"
(( pull > edge + 100 && still == pull && farther > still + 100 )) || {
  echo "edge scrolling fought the finger"
  exit 1
}

# A wheel reversal starts from the visible strip. The next 30 finger units
# should move about 96 px relative to that snap, without replaying either pull.
pointer_step wheel
wheel=$(strip_x)
pointer_step resumed
resumed=$(strip_x)
echo "wheel $wheel resumed $resumed"
(( wheel < farther && wheel > farther - 660 && resumed > wheel + 70 && resumed < wheel + 120 )) || {
  echo "wheel or finger resumed from a stale offset"
  exit 1
}

released_at=$(date +%s%3N)
pointer_step restart
restart=$(strip_x)
[[ $restart == "$wheel" ]] || { echo "edge restarted without its delay: $wheel -> $restart"; exit 1; }
await_scroll "$((restart - 80))" > /dev/null
(( $(date +%s%3N) - released_at >= 500 )) || { echo "edge skipped its configured delay"; exit 1; }
pointer_step middle
middle=$(strip_x)
pointer_step suspended
[[ $(strip_x) == "$middle" ]] || { echo "edge kept moving during a middle press"; exit 1; }

# A vertical finger pan shifts the visible blue cards up. Keep that stream
# open and require the horizontal edge to continue on the same row.
pointer_step again
await_scroll "$((middle - 80))" > /dev/null
before_y=$(row_y)
pointer_step perpendicular
after_y=$(row_y)
echo "row y: $before_y -> $after_y"
(( before_y > 100 && after_y > 0 && after_y < before_y - 40 )) || { echo "the row did not pan"; exit 1; }
await_scroll "$(($(strip_x) - 80))" > /dev/null
pointer_release
