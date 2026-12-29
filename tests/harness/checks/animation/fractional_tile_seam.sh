#!/usr/bin/env bash
# Regression check: touching tiled windows (gap = 0) must not leak the backdrop
# through a 1 px seam during column scrolling or workspace switching on a
# fractionally scaled output.
set -euo pipefail

source "$UMBRIEL_HARNESS_LIB"

fail() {
  echo "$*" >&2
  exit 1
}

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[output."HEADLESS-1"]
scale = 1.5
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
default_extent_fraction = 0.4

[animation]
enabled = true
duration_ms = 1000
curve = "linear"
EOF

"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle

OPAQUE_BUFFER=1 FILL_COLOR=0xFFFF0000 RESIZE_FILL_COLOR=0xFFFF0000 \
  "$UMBRIEL_UNMAP_CLIENT" seam-a &
await_window seam-a

OPAQUE_BUFFER=1 FILL_COLOR=0xFF0000FF RESIZE_FILL_COLOR=0xFF0000FF \
  "$UMBRIEL_UNMAP_CLIENT" seam-b &
await_window seam-b

OPAQUE_BUFFER=1 FILL_COLOR=0xFFFF0000 RESIZE_FILL_COLOR=0xFFFF0000 \
  "$UMBRIEL_UNMAP_CLIENT" seam-c &
await_window seam-c

"$UMBRIEL" msg window-focus-left > /dev/null
"$UMBRIEL" msg window-focus-left > /dev/null
"$UMBRIEL" settle

SHOT="$UMBRIEL_RUNTIME_DIR/seam.png"
grim "$SHOT"
rest_leaks=$("$UMBRIEL_PIXEL_PROBE" "$SHOT" count 'g > 0.8 && r < 0.2 && b < 0.2')
if [[ "$rest_leaks" -ne 0 ]]; then
  fail "expected 0 green backdrop pixels at rest, got $rest_leaks"
fi
rest_blue_bbox=$("$UMBRIEL_PIXEL_PROBE" "$SHOT" bbox 'b > 0.8 && r < 0.2 && g < 0.2')
read -r rest_blue_x _ _ _ <<< "$rest_blue_bbox"

# Phase 1: Column scroll right then left at gap = 0 (reproduces per-window origin rounding seam).
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg window-focus-right > /dev/null
"$UMBRIEL" msg window-focus-right > /dev/null

moved=0
for step in 1 2 3 4 5 6 7 8 9; do
  "$UMBRIEL" clock-advance 100
  grim "$SHOT"
  leaks=$("$UMBRIEL_PIXEL_PROBE" "$SHOT" count 'g > 0.8 && r < 0.2 && b < 0.2')
  if [[ "$leaks" -ne 0 ]]; then
    fail "column scroll right step $step leaked $leaks green backdrop pixels"
  fi
  if [[ "$step" -eq 5 ]]; then
    mid_blue_bbox=$("$UMBRIEL_PIXEL_PROBE" "$SHOT" bbox 'b > 0.8 && r < 0.2 && g < 0.2')
    read -r mid_blue_x _ _ _ <<< "$mid_blue_bbox"
    if [[ "$mid_blue_x" -ne "$rest_blue_x" ]]; then
      moved=1
    fi
  fi
done
if [[ "$moved" -ne 1 ]]; then
  fail "column scroll right did not move seam-b (x stayed at $rest_blue_x)"
fi

"$UMBRIEL" clock-advance 10000
"$UMBRIEL" settle

"$UMBRIEL" msg window-focus-left > /dev/null
"$UMBRIEL" msg window-focus-left > /dev/null
for step in 1 2 3 4 5 6 7 8 9; do
  "$UMBRIEL" clock-advance 100
  grim "$SHOT"
  leaks=$("$UMBRIEL_PIXEL_PROBE" "$SHOT" count 'g > 0.8 && r < 0.2 && b < 0.2')
  if [[ "$leaks" -ne 0 ]]; then
    fail "column scroll left step $step leaked $leaks green backdrop pixels"
  fi
done

# Phase 2: Workspace switch at gap = 0.
"$UMBRIEL" clock-advance 10000
"$UMBRIEL" settle

"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
ws_checked=0
ws_moved=0
prev_blue_h=""
for step in 1 2 3 4 5 6 7 8; do
  "$UMBRIEL" clock-advance 30
  grim "$SHOT"
  red_bbox=$("$UMBRIEL_PIXEL_PROBE" "$SHOT" bbox 'r > 0.8 && b < 0.2 && g < 0.2' || true)
  blue_bbox=$("$UMBRIEL_PIXEL_PROBE" "$SHOT" bbox 'b > 0.8 && r < 0.2 && g < 0.2' || true)
  if [[ -n "$red_bbox" && -n "$blue_bbox" ]]; then
    read -r red_x _ red_w _ <<< "$red_bbox"
    read -r blue_x blue_y blue_w blue_h <<< "$blue_bbox"
    if [[ -n "$prev_blue_h" && "$blue_h" -ne "$prev_blue_h" ]]; then
      ws_moved=1
    fi
    prev_blue_h="$blue_h"
    seam_left=$((red_x < blue_x ? red_x : blue_x))
    red_right=$((red_x + red_w))
    blue_right=$((blue_x + blue_w))
    seam_right=$((red_right > blue_right ? red_right : blue_right))
    span_w=$((seam_right - seam_left))
    if [[ "$span_w" -gt 0 && "$blue_h" -gt 0 ]]; then
      ws_checked=$((ws_checked + 1))
      leaks=$("$UMBRIEL_PIXEL_PROBE" "$SHOT" count 'g > 0.8 && r < 0.2 && b < 0.2' "${span_w}x${blue_h}+${seam_left}+${blue_y}")
      if [[ "$leaks" -ne 0 ]]; then
        fail "workspace switch step $step leaked $leaks green backdrop pixels between touching tiles"
      fi
    fi
  fi
done
if [[ "$ws_checked" -eq 0 || "$ws_moved" -eq 0 ]]; then
  fail "workspace switch did not observe moving touching tiles (checked=$ws_checked moved=$ws_moved)"
fi

# Phase 3: Mixed resize + move at scale 1.25, gap 0. A resizing column and its
# moving neighbour must use the same edge-rounding rule so no 1 px seam opens.
"$UMBRIEL" clock-advance 10000
"$UMBRIEL" clock-resume
"$UMBRIEL" settle
"$UMBRIEL" msg workspace-switch --index 1 > /dev/null
"$UMBRIEL" settle

sed -i 's/^scale = 1\.5$/scale = 1.25/' "$UMBRIEL_CONFIG"
sed -i 's/^default_extent_fraction = 0\.4$/default_extent_fraction = 0.5/' "$UMBRIEL_CONFIG"
cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation.windows_move]
enabled = true
duration_ms = 1000
curve = "linear"

[animation.windows_resize]
enabled = true
duration_ms = 1000
curve = "linear"
EOF
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle

reloaded_scale=$("$UMBRIEL" outputs --json | jq -r '.[0].scale')
if [[ "$reloaded_scale" != "1.25" ]]; then
  fail "Phase 3 config-reload did not apply scale 1.25 (got $reloaded_scale)"
fi

"$UMBRIEL" msg window-set-primary-extent 0.5 > /dev/null
"$UMBRIEL" settle

"$UMBRIEL" clock-freeze
"$UMBRIEL" msg window-set-primary-extent 0.70 > /dev/null
first_blue_x=""
moved=0
for step in $(seq 1 20); do
  "$UMBRIEL" clock-advance 25 > /dev/null
  grim "$SHOT"
  read -r bx by bw bh <<< "$("$UMBRIEL_PIXEL_PROBE" "$SHOT" bbox 'b > 0.8 && r < 0.2 && g < 0.2')"
  if [[ "$bw" -le 0 ]]; then
    fail "mixed resize+move step $step missing blue neighbour tile (blue=${bw}x${bh})"
  fi
  if [[ -z "$first_blue_x" ]]; then
    first_blue_x=$bx
  elif ((bx > first_blue_x)); then
    moved=1
  fi
  leaks=$("$UMBRIEL_PIXEL_PROBE" "$SHOT" count 'g > 0.8 && r < 0.2 && b < 0.2')
  if [[ "$leaks" -ne 0 ]]; then
    fail "mixed resize+move step $step leaked $leaks green backdrop pixels"
  fi
done
if [[ "$moved" -eq 0 ]]; then
  fail "mixed resize+move did not observe neighbour shift from resize (blue_x stayed at $first_blue_x)"
fi
