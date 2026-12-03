#!/usr/bin/env bash
# The tabs of a joined or framed bar touch, leaving nothing of the bar uncovered; otherwise they keep tab_gap, even with
# no gap between the bar and its window.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly FRAME="$UMBRIEL_RUNTIME_DIR/frame.png"
readonly TAB_PX='r > 0.9 && b < 0.1'

cat >> "$UMBRIEL_CONFIG" <<'EOC'

[animation]
enabled = false

[layout.tabs]
default_display = "tabbed"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[appearance.tab_bar]
title_format = ""
attach = "none"
gap = 0
height = 24
tab_gap = 6

[colors.tab_bar]
background = "#FFFF00FF"
active = "#FF0000FF"
EOC
"$UMBRIEL" msg config-reload > /dev/null

count=0
for title in one two; do
  FILL_COLOR=0xFF202020 RESIZE_FILL_COLOR=0xFF202020 "$CLIENT" "$title" 300 200 > /dev/null 2>&1 &
  count=$((count + 1))
  for _ in $(seq 80); do
    [[ $("$UMBRIEL" windows --json | jq length) == "$count" ]] && break
    sleep 0.05
  done
  "$UMBRIEL" settle
done
"$UMBRIEL" msg window-consume-left > /dev/null

while read -r attach gap uncovered; do
  sed -i "s/^attach = .*/attach = \"$attach\"/; s/^gap = .*/gap = $gap/" "$UMBRIEL_CONFIG"
  "$UMBRIEL" msg config-reload > /dev/null
  "$UMBRIEL" settle
  grim "$FRAME"
  read -r _ _ w h <<< "$("$UMBRIEL_PIXEL_PROBE" "$FRAME" bbox "$TAB_PX")"
  left=$((w * h - $("$UMBRIEL_PIXEL_PROBE" "$FRAME" count "$TAB_PX")))
  if [[ $left != "$uncovered" ]]; then
    echo "attach $attach, gap $gap: the tabs leave $left pixels of their bar uncovered, not $uncovered"
    exit 1
  fi
done << 'EOC'
none 0 144
joined 0 0
none 0 144
framed 4 0
none 4 144
joined 4 0
EOC

echo "attached tabs touched, and separate ones kept their gap"
