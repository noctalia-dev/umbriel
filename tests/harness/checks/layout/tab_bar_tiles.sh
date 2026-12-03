#!/usr/bin/env bash
# The tabs of a bar that meets its window touch, leaving nothing of the bar uncovered; apart from it they keep tab_gap.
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
framed = false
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

while read -r framed gap uncovered; do
  sed -i "s/^framed = .*/framed = $framed/; s/^gap = .*/gap = $gap/" "$UMBRIEL_CONFIG"
  "$UMBRIEL" msg config-reload > /dev/null
  "$UMBRIEL" settle
  grim "$FRAME"
  read -r _ _ w h <<< "$("$UMBRIEL_PIXEL_PROBE" "$FRAME" bbox "$TAB_PX")"
  left=$((w * h - $("$UMBRIEL_PIXEL_PROBE" "$FRAME" count "$TAB_PX")))
  if [[ $left != "$uncovered" ]]; then
    echo "framed $framed, gap $gap: the tabs leave $left pixels of their bar uncovered, not $uncovered"
    exit 1
  fi
done << 'EOC'
false 0 0
true 4 0
false 4 144
EOC

echo "attached tabs touched, and separate ones kept their gap"
