#!/usr/bin/env bash
# Both directions of the manual maximize-to-edges toggle must animate a tiled window's size.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly TITLE=maximize-to-edges-animation
readonly IMAGE="$UMBRIEL_RUNTIME_DIR/maximize-to-edges.png"

presented_width() {
  grim -o HEADLESS-1 "$IMAGE"
  "$UMBRIEL_PIXEL_PROBE" "$IMAGE" count 'r > 0.9 && g < 0.1 && b < 0.1' 1280x1+0+360
}

cat >> "$UMBRIEL_CONFIG" <<'EOF'
[animation]
enabled = true
[animation.windows_in]
enabled = false
[animation.windows_move]
enabled = true
duration_ms = 1000
curve = "linear"
[animation.windows_resize]
enabled = true
duration_ms = 1000
curve = "linear"
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
[appearance.title_bar]
mode = "off"
[appearance.shadow]
enabled = false
[colors]
backdrop = "#000000FF"
[layout]
mode = "scrolling"
gap = 8
[layout.scrolling]
default_extent_fraction = 0.5
center_focused = "never"
center_underfull_strip = false
EOF
"$UMBRIEL" msg config-reload > /dev/null

FILL_COLOR=0xFFFF0000 RESIZE_FILL_COLOR=0xFFFF0000 \
  "$UMBRIEL_UNMAP_CLIENT" "$TITLE" 1280 720 > "$UMBRIEL_RUNTIME_DIR/client.log" 2>&1 &
await_window "$TITLE"
"$UMBRIEL" settle
normal_width=$(presented_width)
(( normal_width > 0 && normal_width < 980 )) || {
  echo "expected a half-width tile, got $normal_width"; exit 1;
}

check_toggle() {
  local label=$1 from=$2 to=$3 committed during after midpoint=$(( ($2 + $3) / 2 ))
  "$UMBRIEL" msg window-toggle-maximize-to-edges > /dev/null
  # The layout waits for the client to commit its new buffer before starting the resize timeline.
  for _ in $(seq 100); do
    committed=$(window_by_title "$TITLE" | jq -r .w)
    [[ $committed == "$to" ]] && break
    sleep 0.025
  done
  [[ $committed == "$to" ]] || { echo "$label: expected committed width $to, got $committed"; return 1; }
  "$UMBRIEL" clock-advance 1
  "$UMBRIEL" clock-advance 500
  during=$(presented_width)
  (( during >= midpoint - 4 && during <= midpoint + 4 )) || {
    echo "$label: expected midpoint near $midpoint ($from -> $to), got $during"; return 1;
  }
  "$UMBRIEL" clock-advance 500
  "$UMBRIEL" settle
  after=$(presented_width)
  (( after == to )) || { echo "$label: expected final width $to, got $after"; return 1; }
}

"$UMBRIEL" clock-freeze
check_toggle maximize "$normal_width" 1280
check_toggle restore 1280 "$normal_width"

echo 'manual maximize-to-edges and restore both animated through intermediate widths'
