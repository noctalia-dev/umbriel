#!/usr/bin/env bash
# A card's copy of an attached bar meets the card as the bar meets its window: a joined one against a straight seam, and
# a framed one inside the border, with nothing showing between them.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly FRAME="$UMBRIEL_RUNTIME_DIR/frame.png"
readonly BAR_PX='r > 0.9 && g < 0.1 && b < 0.1'
readonly BORDER_PX='b > 0.9 && r < 0.1 && g < 0.1'
readonly BEHIND_PX='g > 0.1'

cat >> "$UMBRIEL_CONFIG" <<'EOC'

[animation]
enabled = false

[overview]
background_blur = false

[layout.tabs]
default_display = "tabbed"

[appearance]
border_width = 8
outer_border_width = 0
corner_radius = 40

[appearance.shadow]
enabled = false

[appearance.tab_bar]
attach = "joined"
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
"$UMBRIEL" msg config-reload > /dev/null

FILL_COLOR=0xFF000000 RESIZE_FILL_COLOR=0xFF000000 "$CLIENT" tab 300 200 > /dev/null 2>&1 &
for _ in $(seq 80); do
  [[ $("$UMBRIEL" windows --json | jq length) == 1 ]] && break
  sleep 0.05
done

for attach in joined framed; do
  for height in 4 60; do
    sed -i "s/^attach = .*/attach = \"$attach\"/; s/^height = .*/height = $height/" "$UMBRIEL_CONFIG"
    "$UMBRIEL" msg config-reload > /dev/null
    "$UMBRIEL" msg overview-open > /dev/null
    "$UMBRIEL" settle
    grim "$FRAME"
    "$UMBRIEL" msg overview-close > /dev/null
    "$UMBRIEL" settle

    read -r bx by bw bh <<< "$("$UMBRIEL_PIXEL_PROBE" "$FRAME" bbox "$BAR_PX")"
    read -r x y w h <<< "$("$UMBRIEL_PIXEL_PROBE" "$FRAME" bbox "$BORDER_PX")"
    # Where the border's top corners would curve.
    left=$("$UMBRIEL_PIXEL_PROBE" "$FRAME" count "$BEHIND_PX" "10x10+$x+$y")
    right=$("$UMBRIEL_PIXEL_PROBE" "$FRAME" count "$BEHIND_PX" "10x10+$((x + w - 10))+$y")
    if [[ $attach == joined ]]; then
      ok=$((left == 0 && right == 0 && by + bh == y && bx >= x && bx + bw <= x + w))
      # Below the curve of a tall bar, the bar is as wide as its border.
      ((height < 60)) || ok=$((ok && bw == w))
    else
      ok=$((left > 0 && right > 0 && by == y + 4))
      # Square content would reach past the curve of a thin bar.
      corner=$("$UMBRIEL_PIXEL_PROBE" "$FRAME" pixel $((x + 1)) $((y + 1)))
      [[ $corner == "0 0 0" ]] && ok=0
    fi
    if ((!ok)); then
      echo "$attach, height $height: bar $bx,$by ${bw}x$bh, border $x,$y ${w}x$h, backdrop $left and $right in its corners"
      exit 1
    fi
    if [[ $("$UMBRIEL_PIXEL_PROBE" "$FRAME" count "$BEHIND_PX" "40x$((bh + 8))+$((x + w / 2 - 20))+$by") != 0 ]]; then
      echo "$attach, height $height: the backdrop shows between the bar and its card"
      exit 1
    fi
  done
done

echo "attached bars met their cards as they meet their windows"
