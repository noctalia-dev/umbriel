#!/usr/bin/env bash
# A bar that meets its window fills exactly the space between its tabs, in the border colour of the window on show, and
# leaves nothing under translucent tabs. A bar apart from its window, or one without tab gaps, draws no divider.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly FRAME="$UMBRIEL_RUNTIME_DIR/frame.png"
readonly RULE_PX='r > 0.9 && b > 0.9 && g < 0.1'
readonly FOCUSED_PX='b > 0.9 && r < 0.1 && g < 0.1'
# The tab gap times the bar's height.
readonly DIVIDER=144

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

[colors.border]
focused = "#0000FFFF"

[colors.tab_bar]
background = "#00FF00FF"
active = "#00FF00FF"

[[window_rule]]
match.title = "^ruled$"
border_color_focused = "#FF00FFFF"
EOC

assert_count() {
  "$UMBRIEL" settle
  grim "$FRAME"
  local count
  count=$("$UMBRIEL_PIXEL_PROBE" "$FRAME" count "$2")
  if [[ $count != "$3" ]]; then
    echo "$1: the divider covers $count pixels, not $3"
    exit 1
  fi
}

bar() {
  sed -i "s/^framed = .*/framed = $1/; s/^gap = .*/gap = $2/; s/^tab_gap = .*/tab_gap = $3/" "$UMBRIEL_CONFIG"
  "$UMBRIEL" msg config-reload > /dev/null
}

"$UMBRIEL" msg config-reload > /dev/null
count=0
for title in plain ruled; do
  FILL_COLOR=0xFF202020 RESIZE_FILL_COLOR=0xFF202020 "$CLIENT" "$title" 300 200 > /dev/null 2>&1 &
  count=$((count + 1))
  for _ in $(seq 80); do
    [[ $("$UMBRIEL" windows --json | jq length) == "$count" ]] && break
    sleep 0.05
  done
  "$UMBRIEL" settle
done
"$UMBRIEL" msg window-consume-left > /dev/null

for framed in false true; do
  bar "$framed" 0 6
  "$UMBRIEL" msg column-focus-tab 2 > /dev/null
  assert_count "framed $framed, the rule's colour" "$RULE_PX" "$DIVIDER"
  "$UMBRIEL" msg column-focus-tab 1 > /dev/null
  assert_count "framed $framed, the configured colour" "$FOCUSED_PX" "$DIVIDER"
  assert_count "framed $framed, the rule's colour gone" "$RULE_PX" 0
  "$UMBRIEL" msg column-focus-tab 2 > /dev/null
  sed -i 's/#00FF00FF/#00FF0080/' "$UMBRIEL_CONFIG"
  "$UMBRIEL" msg config-reload > /dev/null
  assert_count "framed $framed, translucent tabs" "$RULE_PX" "$DIVIDER"
  assert_count "framed $framed, under translucent tabs" 'r > 0.2 && g > 0.2' 0
  sed -i 's/#00FF0080/#00FF00FF/' "$UMBRIEL_CONFIG"
  bar "$framed" 0 0
  assert_count "framed $framed, no tab gap" "$RULE_PX" 0
done
bar false 4 6
assert_count "apart" "$RULE_PX" 0

echo "dividers filled the tab gaps in the shown window's border colour, and only there"
