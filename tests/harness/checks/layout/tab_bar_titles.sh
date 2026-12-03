#!/usr/bin/env bash
# The shown tab keeps its title above its fill, whichever style the bar has, after another tab shows and after a reload
# changes how the bar meets its window.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly FRAME="$UMBRIEL_RUNTIME_DIR/frame.png"
readonly TITLE_PX='r > 0.5 && b > 0.5 && g < 0.3'

cat >> "$UMBRIEL_CONFIG" <<'EOC'

[animation]
enabled = false

[layout.tabs]
default_display = "tabbed"

[appearance.tab_bar]
style = "block"
framed = false
gap = 4
font = "sans 14"

[colors.tab_bar]
background = "#000000FF"
text = "#00FFFFFF"
active = "#000000FF"
active_text = "#FF00FFFF"
EOC

capture() {
  "$UMBRIEL" settle
  grim "$FRAME"
}

assert_title() {
  capture
  if [[ $("$UMBRIEL_PIXEL_PROBE" "$FRAME" count "$TITLE_PX") == 0 ]]; then
    echo "$1: the shown tab's title is covered"
    exit 1
  fi
}

"$UMBRIEL" msg config-reload > /dev/null
count=0
for title in MMMM WWWW; do
  FILL_COLOR=0xFF202020 RESIZE_FILL_COLOR=0xFF202020 "$CLIENT" "$title" 300 200 > /dev/null 2>&1 &
  count=$((count + 1))
  for _ in $(seq 80); do
    [[ $("$UMBRIEL" windows --json | jq length) == "$count" ]] && break
    sleep 0.05
  done
  "$UMBRIEL" settle
done
"$UMBRIEL" msg window-consume-left > /dev/null

for style in folder pill block; do
  for bar in "false 4" "false 0" "true 4" "false 4"; do
    read -r framed gap <<< "$bar"
    sed -i "s/^style = .*/style = \"$style\"/; s/^framed = .*/framed = $framed/; s/^gap = .*/gap = $gap/" "$UMBRIEL_CONFIG"
    "$UMBRIEL" msg config-reload > /dev/null
    assert_title "$style, framed $framed, gap $gap, reloaded"
    for _ in 1 2; do
      "$UMBRIEL" msg column-focus-tab-next > /dev/null
      assert_title "$style, framed $framed, gap $gap, next tab"
    done
  done
done

echo "every style kept the shown tab's title above its fill"
