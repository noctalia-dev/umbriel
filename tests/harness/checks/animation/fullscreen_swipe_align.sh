#!/usr/bin/env bash
# Regression check: a fullscreen tiled window in scrolling mode must stay sealed
# and aligned with its adjacent normal tiled neighbor during interactive swipe
# scrolling and release (no 2x speed drift, no detachment gap, no overlap).
set -euo pipefail

source "$UMBRIEL_HARNESS_LIB"

fail() {
  echo "$*" >&2
  exit 1
}

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[output."HEADLESS-1"]
scale = 1.0
workspaces = 2
workspace_axis = "vertical"

[colors]
backdrop = "#00FF00FF"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[layout]
mode = "scrolling"
gap = 0

[layout.scrolling]
default_extent_fraction = 0.5

[animation]
enabled = true
duration_ms = 1000
curve = "linear"
EOF

"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle

OPAQUE_BUFFER=1 FILL_COLOR=0xFFFF0000 RESIZE_FILL_COLOR=0xFFFF0000 \
  "$UMBRIEL_UNMAP_CLIENT" fs-a &
await_window fs-a

OPAQUE_BUFFER=1 FILL_COLOR=0xFF0000FF RESIZE_FILL_COLOR=0xFF0000FF \
  "$UMBRIEL_UNMAP_CLIENT" norm-b &
await_window norm-b

"$UMBRIEL" msg window-focus-left > /dev/null
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
"$UMBRIEL" settle

SHOT="$UMBRIEL_RUNTIME_DIR/fs-swipe.png"

check_seam() {
  local label=$1
  grim "$SHOT"
  local leaks red_bbox blue_bbox
  leaks=$("$UMBRIEL_PIXEL_PROBE" "$SHOT" count 'g > 0.8 && r < 0.2 && b < 0.2')
  red_bbox=$("$UMBRIEL_PIXEL_PROBE" "$SHOT" bbox 'r > 0.8 && g < 0.2 && b < 0.2' || true)
  blue_bbox=$("$UMBRIEL_PIXEL_PROBE" "$SHOT" bbox 'b > 0.8 && r < 0.2 && g < 0.2' || true)
  if [[ "$leaks" -ne 0 ]]; then
    fail "$label: green backdrop leaks detected: green_leaks=$leaks red=[$red_bbox] blue=[$blue_bbox]"
  fi
  if [[ -z "$red_bbox" || -z "$blue_bbox" ]]; then
    echo "MISSING $label red=[$red_bbox] blue=[$blue_bbox] leaks=$leaks"
    return 2
  fi
  local red_x red_y red_w red_h blue_x blue_y blue_w blue_h
  read -r red_x red_y red_w red_h <<< "$red_bbox"
  read -r blue_x blue_y blue_w blue_h <<< "$blue_bbox"
  local red_right=$((red_x + red_w))
  if [[ "$leaks" -ne 0 || "$red_right" -ne "$blue_x" ]]; then
    fail "$label: fullscreen detached/misaligned from neighbor: red_right=$red_right blue_x=$blue_x gap=$((blue_x - red_right)) green_leaks=$leaks (red=${red_w}x${red_h}+${red_x}+${red_y} blue=${blue_w}x${blue_h}+${blue_x}+${blue_y})"
  fi
}

# Verify fullscreen covers the full output at rest.
grim "$SHOT"
rest_red_bbox=$("$UMBRIEL_PIXEL_PROBE" "$SHOT" bbox 'r > 0.8 && g < 0.2 && b < 0.2' || true)
if [[ -z "$rest_red_bbox" ]]; then
  fail "expected fullscreen fs-a (red) to be visible at rest"
fi
read -r rest_rx rest_ry rest_rw rest_rh <<< "$rest_red_bbox"
if [[ "$rest_rw" -lt 1278 || "$rest_rh" -lt 718 ]]; then
  fail "expected fs-a to fill 1280x720 at rest, got ${rest_rw}x${rest_rh}+${rest_rx}+${rest_ry}"
fi

# Phase 1: Interactive swipe left to reveal norm-b beside fs-a.
# First update locks the horizontal axis (beginScroll); second update drives updateScroll.
"$UMBRIEL" clock-freeze
"$UMBRIEL" swipe-test begin 1000 > /dev/null
"$UMBRIEL" swipe-test update 1016 -20 0 > /dev/null
"$UMBRIEL" swipe-test update 1050 -100 0 > /dev/null
"$UMBRIEL" clock-advance 16

check_seam "interactive-swipe"

# Phase 2: Release swipe and check seam during the settle animation.
"$UMBRIEL" swipe-test end 1100 0 > /dev/null
checked_settle_steps=0
for step in 1 2 3 4 5; do
  "$UMBRIEL" clock-advance 80
  rc=0
  check_seam "settle-step-$step" || rc=$?
  if [[ "$rc" -eq 0 ]]; then
    checked_settle_steps=$((checked_settle_steps + 1))
  elif [[ "$rc" -eq 1 ]]; then
    exit 1
  fi
done
if [[ "$checked_settle_steps" -eq 0 ]]; then
  fail "no settle steps had both fs-a and norm-b visible to check seam"
fi
