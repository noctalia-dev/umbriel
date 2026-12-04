#!/usr/bin/env bash
# A closing tab's border starts where the window drew it: around the bar it was framed with, or square along the seam of
# the bar it was joined to. Only then does it shrink.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly FRAME="$UMBRIEL_RUNTIME_DIR/frame.png"
readonly BORDER_PX='b > 0.6 && r < 0.1 && g < 0.3'

cat >> "$UMBRIEL_CONFIG" <<'EOC'

[animation.windows_in]
enabled = false

[animation.windows_move]
enabled = false

[animation.windows_out]
style = "popin"
duration_ms = 100000
curve = "linear"

[layout.tabs]
default_display = "tabbed"

[appearance]
border_width = 4
outer_border_width = 0
corner_radius = 40

[appearance.shadow]
enabled = false

[appearance.tab_bar]
attach = "joined"
position = "top"
title_format = ""
height = 60

[colors]
backdrop = "#00FF00FF"

[colors.border]
focused = "#0000FFFF"
unfocused = "#0000FFFF"

[colors.tab_bar]
active = "#FF0000FF"
background = "#FF0000FF"
EOC

border() { "$UMBRIEL_PIXEL_PROBE" "$FRAME" bbox "$BORDER_PX"; }
corners() {
  local dx dy
  for dx in 0 $((w - 8)); do
    for dy in 0 $((h - 8)); do
      (($("$UMBRIEL_PIXEL_PROBE" "$FRAME" count "$BORDER_PX" "8x8+$((x + dx))+$((y + dy))") > 0)) && echo -n 1 || echo -n 0
    done
  done
}

"$UMBRIEL" msg config-reload > /dev/null
for position in top bottom left right; do
  for attach in joined framed; do
    sed -i "s/^attach = .*/attach = \"$attach\"/; s/^position = .*/position = \"$position\"/" "$UMBRIEL_CONFIG"
    "$UMBRIEL" msg config-reload > /dev/null
    FILL_COLOR=0xFF000000 RESIZE_FILL_COLOR=0xFF000000 "$CLIENT" "$attach-$position" 300 200 > /dev/null 2>&1 &
    for _ in $(seq 80); do
      [[ $("$UMBRIEL" windows --json | jq length) == 1 ]] && break
      sleep 0.05
    done
    "$UMBRIEL" settle
    grim "$FRAME"
    read -r x y w h <<< "$(border)"
    before="$x $y $w $h $(corners)"
    "$UMBRIEL" clock-freeze
    "$UMBRIEL" msg window-close > /dev/null
    for _ in $(seq 80); do
      [[ $("$UMBRIEL" windows --json | jq length) == 0 ]] && break
      sleep 0.05
    done
    "$UMBRIEL" clock-advance 100
    grim "$FRAME"
    read -r x y w h <<< "$(border)"
    after="$x $y $w $h $(corners)"
    "$UMBRIEL" clock-advance 100000
    "$UMBRIEL" clock-resume
    "$UMBRIEL" settle
    read -r x y w h shape <<< "$before"
    read -r ax ay aw ah after_shape <<< "$after"
    # The shrink has barely started: no edge has moved more than two pixels.
    moved=$((ax - x > 2 || ay - y > 2 || x + w - ax - aw > 2 || y + h - ay - ah > 2))
    if ((moved)) || [[ $shape != "$after_shape" ]]; then
      echo "$attach $position: closing redrew the border from $before to $after"
      exit 1
    fi
  done
done

echo "closing tabs kept their borders' shape"
