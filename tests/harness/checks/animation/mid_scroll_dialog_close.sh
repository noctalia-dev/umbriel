#!/usr/bin/env bash
# Closing an attached dialog while its parent is mid-scroll must capture the
# close snapshot at the dialog's presented position rather than snapping to its
# resting layoutX() by the remaining scroll delta.
set -euo pipefail

source "$UMBRIEL_HARNESS_LIB"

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
center_focused = "never"
center_underfull_strip = false

[animation]
enabled = true
duration_ms = 1000
curve = "linear"

[animation.windows_out]
enabled = true
duration_ms = 1000
curve = "linear"

[[window_rule]]
match.title = "^mid-dialog$"
dim_behind = 0.5
EOF
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle

OPAQUE_BUFFER=1 FILL_COLOR=0xFFFF0000 RESIZE_FILL_COLOR=0xFFFF0000 \
  "$UMBRIEL_UNMAP_CLIENT" dialog-col-a &
await_window dialog-col-a

EXPORT_TOPLEVEL=1 "$UMBRIEL_SEAT_LOG_CLIENT" dialog-parent \
  > "$UMBRIEL_RUNTIME_DIR/dialog-parent.log" 2>&1 &
await_window dialog-parent
await_lines "$UMBRIEL_RUNTIME_DIR/dialog-parent.log" "exported handle=" 1
handle=$(sed -n 's/^exported handle=//p' "$UMBRIEL_RUNTIME_DIR/dialog-parent.log")

OPAQUE_BUFFER=1 FILL_COLOR=0xFFFF00FF RESIZE_FILL_COLOR=0xFFFF00FF \
  "$UMBRIEL_UNMAP_CLIENT" dialog-col-c &
await_window dialog-col-c

# Focus dialog-col-a first so dialog-col-a is at x=0..640 and dialog-parent is
# at x=640..1280, then focus dialog-parent without scrolling.
"$UMBRIEL" msg window-focus-left > /dev/null
"$UMBRIEL" msg window-focus-left > /dev/null
"$UMBRIEL" settle
"$UMBRIEL" msg window-focus-right > /dev/null
"$UMBRIEL" settle

OPAQUE_BUFFER=1 TRANSIENT_FOREIGN_HANDLE=$handle FILL_COLOR=0xFF00FF00 \
  RESIZE_FILL_COLOR=0xFF00FF00 "$UMBRIEL_UNMAP_CLIENT" mid-dialog 200 150 \
  > "$UMBRIEL_RUNTIME_DIR/mid-dialog.log" 2>&1 &
await_window mid-dialog
"$UMBRIEL" settle

dialog_id=$(window_by_title mid-dialog | jq -r '.id')
SHOT="$UMBRIEL_RUNTIME_DIR/mid-scroll-dialog.png"

green_left() {
  grim "$SHOT"
  local bbox
  bbox=$("$UMBRIEL_PIXEL_PROBE" "$SHOT" bbox 'g > 0.4 && r < 0.2 && b < 0.2' || true)
  local w
  w=$(awk '{ print $3 }' <<< "$bbox")
  if [[ -z "$w" || "$w" == "0" ]]; then
    echo "green dialog not visible in $SHOT (bbox='$bbox')" >&2
    exit 1
  fi
  awk '{ print $1 }' <<< "$bbox"
}

start_x=$(green_left)

# Scroll the strip right by focusing dialog-col-c (640 px scroll) and freeze
# halfway through so dialog-parent and mid-dialog are displaced by ~320 px.
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg window-focus-right > /dev/null
"$UMBRIEL" clock-advance 500 > /dev/null

mid_x=$(green_left)
if (( start_x - mid_x < 150 )); then
  echo "scenario never engaged: dialog did not scroll enough (start_x=$start_x mid_x=$mid_x)"
  exit 1
fi

# The dialog's dim_behind backdrop must stay pinned to the output during the
# parent's scroll rather than shifting off the left edge (where red dialog-col-a
# is still visible).
assert_region_rgb "$SHOT" "10x10+20+20" 128 0 0 'dim_behind stays pinned to left edge mid-scroll'

# Close the dialog mid-scroll; its close snapshot must stay at mid_x instead of
# jumping to the resting post-scroll position.
"$UMBRIEL" msg window-close "$dialog_id" > /dev/null
"$UMBRIEL" clock-advance 16 > /dev/null

close_x=$(green_left)

delta=$(( close_x - mid_x ))
if (( delta < 0 )); then
  delta=$(( -delta ))
fi
if (( delta > 8 )); then
  echo "dialog close snapshot jumped mid-scroll: start_x=$start_x mid_x=$mid_x close_x=$close_x (delta=$delta)"
  exit 1
fi

echo "dialog close snapshot stayed at presented position mid-scroll (start_x=$start_x mid_x=$mid_x close_x=$close_x)"
