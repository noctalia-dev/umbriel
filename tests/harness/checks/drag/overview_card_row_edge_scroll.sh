#!/usr/bin/env bash
# harness: outputs=1
# A held overview card at the strip edge slides the strip of the row under the drag pointer (its drop target),
# not the active workspace's.
# Asserts: the hovered row's columns slide (>50 px) while the active row's stay put, then the drop lands on the
# hovered row.
set -euo pipefail

source "$UMBRIEL_HARNESS_LIB"

readonly BTN_LEFT=272
readonly OUTPUT_W=1280
readonly OUTPUT_H=720

spawn_client() {
  foot --title="card-row-$1" sh -c 'sleep 120' > /dev/null 2>&1 &
}

window_x() {
  jq -r --arg title "$1" '.[] | select(.title == $title) | .x' <<< "$2"
}

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[output."HEADLESS-1"]
workspaces = 3

[layout.scrolling]
default_extent_fraction = 0.5
center_focused = "never"

[overview]
background_blur = false
shortcuts = false
zoom = 0.5
EOF
"$UMBRIEL" msg config-reload > /dev/null

"$UMBRIEL" msg workspace-switch --index 3 > /dev/null
"$UMBRIEL" msg workspace-set-layout stacking > /dev/null
count=0
for ws in 1 2; do
  "$UMBRIEL" msg workspace-switch --index "$ws" > /dev/null
  for id in $(seq 1 4); do
    spawn_client "$ws-$id"
    count=$((count + 1))
    for _ in $(seq 60); do
      [[ $("$UMBRIEL" windows --json | jq 'length') -eq $count ]] && break
      sleep 0.25
    done
  done
done
"$UMBRIEL" msg column-focus-first > /dev/null
"$UMBRIEL" settle
"$UMBRIEL" msg workspace-switch --index 1 > /dev/null
"$UMBRIEL" msg column-focus-first > /dev/null
"$UMBRIEL" settle

windows=$("$UMBRIEL" windows --json)
if (( $(window_x card-row-2-4 "$windows") < OUTPUT_W )); then
  echo "workspace 2's last column began inside its viewport instead of offscreen: $windows"
  exit 1
fi

"$UMBRIEL_POINTER_CLIENT" "$OUTPUT_W" "$OUTPUT_H" move 640 360
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle

# Enter the right edge on stacking workspace 3, then pan workspace 2 under the stationary
# pointer. Its strip must start moving while the vertical finger stream is still live.
start_x=$(jq -r '.[] | select(.title == "card-row-1-1") | (.x + .w / 2 | round)' <<< "$windows")
start_y=$(jq -r '.[] | select(.title == "card-row-1-1") | (.y + .h / 2 | round)' <<< "$windows")
press_x=$((320 + start_x / 2))
press_y=$((180 + start_y / 2))

pointer_hold "$OUTPUT_W" "$OUTPUT_H" \
  move "$press_x" "$press_y" press "$BTN_LEFT" move $((press_x + 20)) "$press_y" \
  -- axis horizontal -300 notch-horizontal -1 axis-stop horizontal mark outward hold \
  axis horizontal -300 move 640 558 axis-stop horizontal mark crossing hold \
  axis horizontal 300 axis-stop horizontal mark gap hold \
  move 640 360 axis vertical 800 axis-stop vertical axis horizontal 300 axis-stop horizontal mark stacked hold \
  move 1279 360 axis vertical -400 mark atedge hold axis-stop vertical release "$BTN_LEFT"

windows=$("$UMBRIEL" windows --json)
base_hover_x=$(window_x card-row-2-4 "$windows")
base_active_x=$(window_x card-row-1-4 "$windows")
echo "probe: post-detach baselines hovered row card-row-2-4 x=$base_hover_x, active row card-row-1-4 x=$base_active_x"

for phase in outward crossing gap stacked; do
  pointer_step "$phase"
  "$UMBRIEL" settle
  windows=$("$UMBRIEL" windows --json)
  [[ $(window_x card-row-1-4 "$windows") == "$base_active_x" ]] || { echo "$phase moved active strip"; exit 1; }
  [[ $(window_x card-row-2-4 "$windows") == "$base_hover_x" ]]
done

pointer_step atedge

slid=false
hover_x=$base_hover_x
for _ in $(seq 120); do
  windows=$("$UMBRIEL" windows --json)
  hover_x=$(window_x card-row-2-4 "$windows")
  if ((hover_x < base_hover_x - 50)); then
    slid=true
    break
  fi
  sleep 0.05
done

active_x=$(window_x card-row-1-4 "$windows")
pointer_release
"$UMBRIEL" settle

if [[ $slid != true ]]; then
  echo "RED: the edge scroll did not slide the hovered row's strip: card-row-2-4 x $base_hover_x -> $hover_x (active row moved x $base_active_x -> $active_x)"
  exit 1
fi

if ((active_x != base_active_x)); then
  echo "RED: the edge scroll panned the ACTIVE row while the card hovered another: card-row-1-4 x $base_active_x -> $active_x"
  exit 1
fi

windows=$("$UMBRIEL" windows --json)
dropped=$(jq -r '.[] | select(.title == "card-row-1-1") | .workspace' <<< "$windows")
ws2=$("$UMBRIEL" workspaces --json | jq -r '.[] | select(.index == 2) | .id')
if [[ $dropped != "$ws2" ]]; then
  echo "the drop did not land on the hovered row: $dropped ($windows)"
  exit 1
fi

echo "GREEN: edge scroll slid the hovered row (card-row-2-4 x $base_hover_x -> $hover_x) with the active row still (x $base_active_x), drop on $dropped"
