#!/usr/bin/env bash
# Regression check: in overview, a focused tiled card's border must not be
# overwritten by an adjacent tiled card that sits later in stacking order
# (gap = 0, border_width = 1, scale = 1.25, overview.zoom = 0.5).
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly IMAGE="$UMBRIEL_RUNTIME_DIR/overview-focus-border-stacking.png"

if [[ ! -x $CLIENT ]]; then
  echo "unmap client is not built"
  exit 1
fi

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[output."HEADLESS-1"]
scale = 1.25

[animation]
enabled = false

[appearance]
border_width = 1
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[colors.border]
focused = "#FF0000FF"
unfocused = "#00FF00FF"

[layout]
mode = "scrolling"
gap = 0

[layout.scrolling]
default_extent_fraction = 0.5

[overview]
background_blur = false
zoom = 0.5
EOF

"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle

spawn() {
  local title=$1 color=$2
  OPAQUE_BUFFER=1 FILL_COLOR="$color" RESIZE_FILL_COLOR="$color" \
    "$CLIENT" "$title" 400 400 > "$UMBRIEL_RUNTIME_DIR/$title.log" 2>&1 &
  await_window "$title"
}

spawn border-left 0xFF0000FF
spawn border-right 0xFF0000FF

window_of() { "$UMBRIEL" windows --json | jq -c --arg title "$1" '.[] | select(.title == $title)'; }
left_id=$(window_of border-left | jq -r .id)
right_id=$(window_of border-right | jq -r .id)

# Focus right last so border-right sits later in stacking order, then focus
# border-left without assuming restack raises tiles (scrolling tiles stay in
# map order on some layouts). Wait a moment and open overview with left focused.
"$UMBRIEL" msg window-focus "$right_id" > /dev/null
"$UMBRIEL" msg window-focus "$left_id" > /dev/null
"$UMBRIEL" settle

"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle

grim "$IMAGE"

# Measure the bounding box of the two blue tiled card interiors and check
# the shared seam column for red (active focus border) vs green (inactive).
read -r lx ly lw lh < <("$UMBRIEL_PIXEL_PROBE" "$IMAGE" bbox 'b > 0.8 && r < 0.2 && g < 0.2')
if ((lw == 0 || lh == 0)); then
  echo "could not locate tiled card interiors in overview"
  exit 1
fi

# At gap = 0, the right edge of the left card meets the left edge of the right
# card near the horizontal center of the combined blue box.
seam_x=$((lx + lw / 2))
probe_x=$((seam_x - 3))
probe_y=$((ly + lh / 4))
probe_h=$((lh / 2))
active_pixels=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" count 'r > 0.3 && g < 0.2' "6x${probe_h}+${probe_x}+${probe_y}")
if ((active_pixels == 0)); then
  echo "focused tiled card's active border was overwritten by the adjacent card at the shared seam (active_pixels=$active_pixels)"
  exit 1
fi

echo "focused tiled card kept $active_pixels active border pixels at the shared seam"
