#!/usr/bin/env bash
# Grabbing a window with Mod+drag while the scrolling strip is mid-motion must
# anchor the drag offset to the window's presented position rather than its
# resting layoutX(), so the window does not jump by the remaining scroll delta.
set -euo pipefail

source "$UMBRIEL_HARNESS_LIB"

readonly BTN_LEFT=272

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[output."HEADLESS-1"]
scale = 1.0

[colors]
backdrop = "#000000FF"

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
  "$UMBRIEL_UNMAP_CLIENT" grab-a &
await_window grab-a

OPAQUE_BUFFER=1 FILL_COLOR=0xFF00FF00 RESIZE_FILL_COLOR=0xFF00FF00 \
  "$UMBRIEL_UNMAP_CLIENT" grab-b &
await_window grab-b

OPAQUE_BUFFER=1 FILL_COLOR=0xFFFF00FF RESIZE_FILL_COLOR=0xFFFF00FF \
  "$UMBRIEL_UNMAP_CLIENT" grab-c &
await_window grab-c

"$UMBRIEL" msg window-focus-left > /dev/null
"$UMBRIEL" msg window-focus-left > /dev/null
"$UMBRIEL" settle

SHOT="$UMBRIEL_RUNTIME_DIR/mid-scroll-grab.png"

green_left() {
  grim "$SHOT"
  local bbox
  bbox=$("$UMBRIEL_PIXEL_PROBE" "$SHOT" bbox 'g > 0.4 && r < 0.2 && b < 0.2' || true)
  local w
  w=$(awk '{ print $3 }' <<< "$bbox")
  if [[ -z "$w" || "$w" -eq 0 ]]; then
    echo ""
    return
  fi
  awk '{ print $1 }' <<< "$bbox"
}

# Start scrolling from col 0 to col 2 (640 px travel) and freeze halfway:
# grab-b (green) sits around x=320 on screen while its resting layoutX is 0.
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg window-focus-right > /dev/null
"$UMBRIEL" msg window-focus-right > /dev/null
"$UMBRIEL" clock-advance 500

mid_x=$(green_left)
if [[ -z "$mid_x" || "$mid_x" -lt 250 || "$mid_x" -gt 390 ]]; then
  echo "expected grab-b near x=320 mid-scroll, got mid_x=${mid_x:-none}" >&2
  exit 1
fi

# Mod+drag grab-b from its presented center by +60 px right (past drag threshold).
grab_x=$((mid_x + 160))
pointer_hold 1280 720 mod logo move "$grab_x" 360 press "$BTN_LEFT" move "$((grab_x + 40))" 360 move "$((grab_x + 60))" 360 \
  -- release "$BTN_LEFT" mod none
"$UMBRIEL" clock-advance 16

dragged_x=$(green_left)
dragged_col=$(window_by_title grab-b | jq -r '.column')
pointer_release
"$UMBRIEL" clock-resume

if [[ "$dragged_col" != "-1" ]]; then
  echo "expected grab-b to be lifted during mid-scroll Mod+drag, got column=$dragged_col" >&2
  exit 1
fi

if [[ -z "$dragged_x" ]]; then
  echo "expected grab-b (green) to remain visible during mid-scroll drag" >&2
  exit 1
fi

# Without fractionalPresentedBox() in beginMove(), offsetX uses layoutX()=0 so
# the window jumps left by ~320 px to ~60; with the fix it moves to ~mid_x + 60.
expected_x=$((mid_x + 60))
diff=$((dragged_x - expected_x))
if (( diff < 0 )); then diff=$((-diff)); fi
if (( diff > 30 )); then
  echo "mid-scroll Mod+drag jumped: mid_x=$mid_x expected_x=$expected_x dragged_x=$dragged_x" >&2
  exit 1
fi

echo "mid-scroll Mod+drag preserved presented position (mid_x=$mid_x dragged_x=$dragged_x)"
