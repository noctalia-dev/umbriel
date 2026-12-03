#!/usr/bin/env bash
# Animated tiled resizes above the 10px threshold hold without double-compositing
# semi-transparent surfaces, crossfade from the pre-resize frame to the new frame
# over a fixed short window without title bar flicker, and apply equally to
# incremental modify-width steps. Steps arriving faster than the client redraws,
# as from a held resize key, keep the window growing.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly SHOTS="$UMBRIEL_RUNTIME_DIR/resize-crossfade"
mkdir -p "$SHOTS"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[colors]
backdrop = "#000000FF"

[colors.title_bar]
background = "#00FF00FF"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.title_bar]
mode = "forced"
height = 32

[appearance.shadow]
enabled = false
[layout]
mode = "scrolling"
gap = 0
default_column_width = 0.5

[animation.windows_in]
enabled = false

[animation.windows_out]
enabled = false

[animation.windows_move]
enabled = true
duration_ms = 600
curve = "linear"

[animation.windows_resize]
enabled = true
duration_ms = 600
curve = "linear"
EOF
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" clock-freeze

# Client draws red initially, then switches to blue on resize so the crossfade
# blend (purple) is directly observable in pixels.
readonly FIFO="$UMBRIEL_RUNTIME_DIR/control"
readonly LOG="$UMBRIEL_RUNTIME_DIR/client.log"
mkfifo "$FIFO"
exec {control_fd}<>"$FIFO"
FILL_COLOR=0x80800000 RESIZE_FILL_COLOR=0x80000080 FOLLOW_CONFIGURES=1 RESIZE_ON_STDIN=1 \
  "$UMBRIEL_UNMAP_CLIENT" "resize-target" 640 720 < "$FIFO" > "$LOG" 2>&1 &
await_window "resize-target"
"$UMBRIEL" clock-advance 1500 > /dev/null

# 1. Discrete preset resize (window-set-primary-extent 0.8 -> 1024px) holds,
# captures the semi-transparent red pre-resize frame without double-compositing
# under the held snapshot, then crossfades red -> blue over a fixed 60ms window
# regardless of the 600ms windows_resize duration.
"$UMBRIEL" msg window-set-primary-extent 0.8 > /dev/null
await_lines "$LOG" 'resize-pending 1024x688' 1 0.025
# Render at least one frame during the hold so frozen history captures red + opaque green title bar.
"$UMBRIEL" clock-advance 10 > /dev/null
grim "$SHOTS/held.png"
# Semi-transparent 50% red over black must stay ~128 (never double-composited to ~192).
read -r held_r held_g held_b _ <<< "$("$UMBRIEL_PIXEL_PROBE" "$SHOTS/held.png" pixel 480 360)"
if (( held_r < 115 || held_r > 140 || held_g > 10 || held_b > 10 )); then
  echo "expected single-composited 50% red during hold, got rgb=($held_r, $held_g, $held_b)"
  exit 1
fi

echo r >&"$control_fd"
await_lines "$LOG" 'resized 1024x688' 1 0.025
# First animated frame (0ms into crossfade): title bar must stay opaque green, never transparent/black.
grim "$SHOTS/crossfade-start.png"
read -r bar0_r bar0_g bar0_b _ <<< "$("$UMBRIEL_PIXEL_PROBE" "$SHOTS/crossfade-start.png" pixel 500 16)"
if (( bar0_g < 245 || bar0_r > 10 || bar0_b > 10 )); then
  echo "expected opaque green title bar at crossfade start, got rgb=($bar0_r, $bar0_g, $bar0_b)"
  exit 1
fi

# At 30ms of the 60ms crossfade (50%), client pixels are blended purple and title bar stays opaque green.
"$UMBRIEL" clock-advance 30 > /dev/null
grim "$SHOTS/crossfade-mid.png"
read -r mid_r mid_g mid_b _ <<< "$("$UMBRIEL_PIXEL_PROBE" "$SHOTS/crossfade-mid.png" pixel 480 360)"
if (( mid_r < 50 || mid_r > 80 || mid_b < 50 || mid_b > 80 || mid_g > 15 )); then
  echo "expected 50% red/blue crossfade blend at 30ms, got rgb=($mid_r, $mid_g, $mid_b)"
  exit 1
fi
read -r bar_r bar_g bar_b _ <<< "$("$UMBRIEL_PIXEL_PROBE" "$SHOTS/crossfade-mid.png" pixel 500 16)"
if (( bar_g < 245 || bar_r > 10 || bar_b > 10 )); then
  echo "expected opaque green title bar mid-crossfade, got rgb=($bar_r, $bar_g, $bar_b)"
  exit 1
fi

# At 70ms (past 60ms, still early in the 600ms resize), crossfade has finished at 50% blue.
"$UMBRIEL" clock-advance 40 > /dev/null
grim "$SHOTS/crossfade-done.png"
read -r done_r done_g done_b _ <<< "$("$UMBRIEL_PIXEL_PROBE" "$SHOTS/crossfade-done.png" pixel 480 360)"
if (( done_r > 10 || done_b < 115 || done_b > 140 )); then
  echo "expected crossfade to complete within 60ms, got rgb=($done_r, $done_g, $done_b)"
  exit 1
fi
# Finish the discrete resize.
"$UMBRIEL" clock-advance 600 > /dev/null
"$UMBRIEL" settle

# 2. Incremental keybind resize above the 10px threshold (window-modify-primary-extent -0.1 -> ~896px)
# also holds and animates smoothly from the current size instead of snapping immediately.
"$UMBRIEL" msg window-modify-primary-extent -0.1 > /dev/null
await_lines "$LOG" 'resize-pending 896x688' 1 0.025
"$UMBRIEL" clock-advance 10 > /dev/null
grim "$SHOTS/step-held.png"
read -r _ _ held_w _ <<< "$("$UMBRIEL_PIXEL_PROBE" "$SHOTS/step-held.png" bbox 'b > 0.35 && r < 0.08 && g < 0.08')"
if (( held_w < 1020 )); then
  echo "expected incremental modify-width above 10px to hold at 1024px before commit, got $held_w"
  exit 1
fi

echo r >&"$control_fd"
await_lines "$LOG" 'resized 896x688' 1 0.025
"$UMBRIEL" clock-advance 300 > /dev/null
grim "$SHOTS/step-mid.png"
read -r _ _ mid_w _ <<< "$("$UMBRIEL_PIXEL_PROBE" "$SHOTS/step-mid.png" bbox 'b > 0.35 && r < 0.08 && g < 0.08')"
if (( mid_w < 940 || mid_w > 980 )); then
  echo "expected incremental modify-width to animate through ~960px at 50%, got $mid_w"
  exit 1
fi

"$UMBRIEL" clock-advance 400 > /dev/null
grim "$SHOTS/step-after-commit.png"
read -r _ _ settled_w _ <<< "$("$UMBRIEL_PIXEL_PROBE" "$SHOTS/step-after-commit.png" bbox 'b > 0.35 && r < 0.08 && g < 0.08')"
if (( settled_w < 894 || settled_w > 898 )); then
  echo "incremental modify-width did not settle at 896, got $settled_w"
  exit 1
fi

# 3. Steps faster than the client redraws, as from a held resize key: retargeting the hold keeps
# its 150ms deadline, and a step during the resize that follows bends it instead of holding again.
"$UMBRIEL" settle
"$UMBRIEL" msg window-modify-primary-extent 0.05 > /dev/null
await_lines "$LOG" 'resize-pending 960x688' 1 0.025
"$UMBRIEL" clock-advance 100 > /dev/null
"$UMBRIEL" msg window-modify-primary-extent 0.05 > /dev/null
await_lines "$LOG" 'resize-pending 1024x688' 2 0.025
"$UMBRIEL" clock-advance 100 > /dev/null
"$UMBRIEL" clock-advance 100 > /dev/null
grim "$SHOTS/repeat-released.png"
read -r _ _ released_w _ <<< "$("$UMBRIEL_PIXEL_PROBE" "$SHOTS/repeat-released.png" bbox 'b > 0.35 && r < 0.08 && g < 0.08')"
# Released 200ms after the hold began, 100ms into 896 -> 1024 is ~917; a hold restarted by the second step is at 896.
if (( released_w < 906 )); then
  echo "a retargeted hold outlived the 150ms redraw wait: still at $released_w"
  exit 1
fi

"$UMBRIEL" msg window-modify-primary-extent 0.05 > /dev/null
await_lines "$LOG" 'resize-pending 1088x688' 1 0.025
"$UMBRIEL" clock-advance 100 > /dev/null
grim "$SHOTS/repeat-bent.png"
read -r _ _ bent_w _ <<< "$("$UMBRIEL_PIXEL_PROBE" "$SHOTS/repeat-bent.png" bbox 'b > 0.35 && r < 0.08 && g < 0.08')"
# 100ms into released_w -> 1088 is ~945; a step that holds again stays at released_w.
if (( bent_w < released_w + 15 )); then
  echo "a step during the running resize held it at $bent_w instead of growing from $released_w"
  exit 1
fi

echo "resizes above 10px crossfade cleanly without double-compositing or title bar flicker, and repeated steps keep growing"
