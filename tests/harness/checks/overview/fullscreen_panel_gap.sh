#!/usr/bin/env bash
# A fullscreen scrolling column spans the whole output, including reserved side panels. Its neighbours must keep
# their configured gap in the overview on both sides.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly FRAME="$UMBRIEL_RUNTIME_DIR/fullscreen-panel-gap.png"
capture_config
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[layout]
mode = "scrolling"
gap = 20
[layout.scrolling]
default_extent_fraction = 0.5
center_focused = "never"
center_underfull_strip = false
[layout.struts]
left = 17
right = 23
[overview]
zoom = 0.5
background_blur = false
[colors.overview]
background_tint = "#000000FF"
workspace_background = "#000000FF"
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

"$UMBRIEL_LAYER_CLIENT" HEADLESS-1 160 exclusive-edge=left > "$UMBRIEL_RUNTIME_DIR/left-panel.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/left-panel.log" ready 1
"$UMBRIEL_LAYER_CLIENT" HEADLESS-1 120 exclusive-edge=right > "$UMBRIEL_RUNTIME_DIR/right-panel.log" 2>&1 &
await_lines "$UMBRIEL_RUNTIME_DIR/right-panel.log" ready 1
"$UMBRIEL" settle

open() {
  FOLLOW_CONFIGURES=1 FILL_COLOR=$2 "$UMBRIEL_UNMAP_CLIENT" "$1" 400 300 > "$UMBRIEL_RUNTIME_DIR/$1.log" 2>&1 &
  await_window "$1"
}
open left 0xFFFF0000
open middle 0xFF00FF00
open right 0xFF0000FF

"$UMBRIEL" msg window-focus "$(window_by_title middle | jq -r .id)" > /dev/null
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
"$UMBRIEL" settle

check_overview() {
  "$UMBRIEL" msg overview-open > /dev/null
  "$UMBRIEL" settle
  grim -o HEADLESS-1 "$FRAME"

  local lx lw mx mw rx rw left_gap right_gap
  read -r lx _ lw _ < <("$UMBRIEL_PIXEL_PROBE" "$FRAME" bbox 'r > 0.9 && g < 0.1 && b < 0.1')
  read -r mx _ mw _ < <("$UMBRIEL_PIXEL_PROBE" "$FRAME" bbox 'g > 0.9 && r < 0.1 && b < 0.1')
  read -r rx _ rw _ < <("$UMBRIEL_PIXEL_PROBE" "$FRAME" bbox 'b > 0.9 && r < 0.1 && g < 0.1')
  if ((lw <= 0 || mw != 640 || rw <= 0)); then
    echo "expected all three cards and a full-width fullscreen card, got widths $lw $mw $rw"
    exit 1
  fi
  left_gap=$((mx - lx - lw))
  right_gap=$((rx - mx - mw))
  if ((left_gap != 10 || right_gap != 10)); then
    echo "expected 10px overview gaps next to the fullscreen card, got left=$left_gap right=$right_gap"
    exit 1
  fi
}

check_overview
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" settle

# Changing the reserved area must not dislodge the focused fullscreen window's snap.
"$UMBRIEL_LAYER_CLIENT" HEADLESS-1 50 exclusive-edge=left > "$UMBRIEL_RUNTIME_DIR/extra-panel.log" 2>&1 &
# The fullscreen view covers the panel, so it receives no frame callback.
for _ in $(seq 100); do
  if "$UMBRIEL" outputs --json | jq -e '.[0].usable_area.x == 210' > /dev/null; then
    break
  fi
  sleep 0.025
done
"$UMBRIEL" outputs --json | jq -e '.[0].usable_area.x == 210' > /dev/null
"$UMBRIEL" settle
middle=$(window_by_title middle)
if ! jq -e '.fullscreen and .x == 0 and .y == 0 and .w == 1280 and .h == 720' <<< "$middle" > /dev/null; then
  echo "fullscreen window moved when the reserved area changed: $middle"
  exit 1
fi
check_overview
echo "fullscreen card spans the output, with both reserved side-panel insets accounted for in the overview gaps"
