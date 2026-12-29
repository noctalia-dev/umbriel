#!/usr/bin/env bash
# Wheel steps move previews under a stationary card. Only release commits the new workspace and slot.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

msg() { "$UMBRIEL" msg "$@" > /dev/null; }
active() { "$UMBRIEL" workspaces --json | jq -er '.[] | select(.active) | .id'; }
focus() { "$UMBRIEL" windows --json | jq -ce '[.[] | select(.focused or .active) | {id, focused, active}] | sort_by(.id)'; }

spawn() {
  FILL_COLOR=$2 RESIZE_FILL_COLOR=$2 FOLLOW_CONFIGURES=1 "$UMBRIEL_UNMAP_CLIENT" "$1" 1280 720 > /dev/null 2>&1 &
  await_window "$1"
}

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
[layout]
gap = 0
[layout.scrolling]
default_extent_fraction = 0.5
center_focused = "never"
[colors.overview]
workspace_background = "#000000FF"
[overview]
background_blur = false
shortcuts = false
zoom = 0.5
scroll_factor_horizontal = 1.0
scroll_factor_vertical = 1.0
[output."HEADLESS-1"]
workspaces = 3
workspace_axis = "vertical"
EOF
msg config-reload
ws1=$(active)
spawn source 0xFFFF00FF
msg workspace-switch --index 2
ws2=$(active)
[[ -n $ws2 && $ws2 != "$ws1" ]]
spawn first 0xFFFFFF00
spawn second 0xFF0000FF
spawn third 0xFF00FF00
spawn fourth 0xFFFF0000
msg column-focus-first
selected_title() { "$UMBRIEL" windows --json | jq -er --arg id "$ws2" '.[] | select(.workspace == $id and .focused) | .title'; }
selected=$(selected_title)
[[ $selected == first ]]

open_drag() {
  msg workspace-switch --index 1
  msg overview-open
  "$UMBRIEL" settle
}

# At half zoom the pointer rests on the middle seam between two half-viewport cards. The
# bottom right sample is clear of the dragged card and hint in either orientation.
preview() {
  local frame=$UMBRIEL_RUNTIME_DIR/preview.png
  "$UMBRIEL" settle
  grim "$frame"
  echo "checking $1"
  assert_region_rgb "$frame" '10x10+880+480' "$2" "$3" "$4" "$1"
  [[ $(active) == "$ws1" && $(focus) == "$lifted" ]] || {
    echo "wheel changed workspace or focus at $1: $(active) $(focus), expected $ws1 $lifted"
    exit 1
  }
}

# Cancel before landing, then enter the previewed row to observe its remembered selection.
open_drag
pointer_hold 1280 720 move 610 360 press 272 move 640 360 -- \
  notch 1 mark row hold notch -1 mark back hold notch 1 mod shift notch 1 mod none mark shifted hold release 272
lifted=$(focus)
pointer_step row
preview second 0 0 255
pointer_step back
preview origin 0 0 0
pointer_step shifted
preview shifted 0 255 0
msg overview-close
pointer_release
msg workspace-switch --index 2
[[ $(selected_title) == "$selected" ]] || { echo "inactive selection changed: $(selected_title) expected $selected"; exit 1; }
msg column-focus-first

drop() {
  local row=$1 strip=$2 position=$3
  local x=610 y=360
  if [[ $position == y ]]; then x=640; y=330; fi
  open_drag
  pointer_hold 1280 720 move "$x" "$y" press 272 move 640 360 -- \
    "$row" 1 mark row hold "$strip" 1 mark next hold "$strip" 1 "$strip" 1 mark limit hold \
    "$strip" -1 mark reversed hold release 272
  lifted=$(focus)
  pointer_step row
  preview second 0 0 255
  pointer_step next
  preview third 0 255 0
  pointer_step limit
  preview fourth 255 0 0
  pointer_step reversed
  preview third 0 255 0
  pointer_release
  "$UMBRIEL" settle
  window_by_title source | jq -e --arg id "$ws2" '.workspace == $id and .focused and .active'
  "$UMBRIEL" windows --json | jq -e --arg axis "$position" '
    INDEX(.title) | .second and .source and .third and .second[$axis] < .source[$axis] and .source[$axis] < .third[$axis]'
}

drop notch notch-horizontal x
msg overview-close
msg window-move-to-workspace --index 1
sed -i 's/workspace_axis = "vertical"/workspace_axis = "horizontal"/' "$UMBRIEL_CONFIG"
msg config-reload
msg workspace-switch --index 2
msg column-focus-first
drop notch-horizontal notch y

# Each side of both hold boundaries starts with a fresh fractional wheel accumulator.
msg overview-close
msg window-move-to-workspace --index 1
sed -i 's/scroll_factor_horizontal = 1.0/scroll_factor_horizontal = 0.5/' "$UMBRIEL_CONFIG"
msg config-reload
msg workspace-switch --index 2
msg column-focus-first
open_drag
pointer_hold 1280 720 move 640 330 notch-horizontal 1 press 272 move 640 360 -- \
  notch-horizontal 1 mark half hold notch-horizontal 1 mark full hold \
  notch-horizontal 1 release 272 notch-horizontal 1 mark outside hold notch-horizontal 1
lifted=$(focus)
pointer_step half
preview half 0 0 0
pointer_step full
preview full 0 0 255
pointer_step outside
[[ $(active) == "$ws2" ]] || { echo 'fraction carried past release'; exit 1; }
pointer_release
[[ $("$UMBRIEL" workspaces --json | jq -er '.[] | select(.active) | .index') == 3 ]]
echo 'Both wheels moved the preview and the drop slot, preserving focus and isolating partial steps.'
