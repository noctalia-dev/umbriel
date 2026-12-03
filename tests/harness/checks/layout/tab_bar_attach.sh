#!/usr/bin/env bash
# A framed bar sits inside its window's border, so a tab group's frame matches a plain window's on every edge, and the
# border returns to the window when the bar hides. A joined bar touches the border's outside. A lone folder tab fills its
# bar.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly FRAME="$UMBRIEL_RUNTIME_DIR/frame.png"
readonly BAR_PX='r > 0.9 && g < 0.1 && b < 0.1'
readonly TAB_PX='g > 0.9 && r < 0.1 && b < 0.1'
readonly BACKING_PX='r > 0.9 && g > 0.9 && b < 0.1'
readonly BACKING_BLEND_PX='r > 0.1 && g > 0.1'
readonly BORDER_PX='b > 0.9 && r < 0.1 && g < 0.1'

cat >> "$UMBRIEL_CONFIG" <<'EOC'

[animation]
enabled = false

[layout.tabs]
default_display = "tabbed"

[appearance]
border_width = 4
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[appearance.tab_bar]
title_format = ""
position = "top"
framed = true
gap = 0
style = "folder"
corner_radius = 8

[colors.border]
focused = "#0000FFFF"

[colors.tab_bar]
active = "#FF0000FF"
background = "#FFFF00FF"
EOC
"$UMBRIEL" msg config-reload > /dev/null

FILL_COLOR=0xFF00FF00 RESIZE_FILL_COLOR=0xFF00FF00 "$CLIENT" tab 300 200 > /dev/null 2>&1 &
for _ in $(seq 80); do
  [[ $("$UMBRIEL" windows --json | jq length) == 1 ]] && break
  sleep 0.05
done

box() { "$UMBRIEL_PIXEL_PROBE" "$FRAME" bbox "$1"; }
capture() {
  "$UMBRIEL" settle
  grim "$FRAME"
}

"$UMBRIEL" msg column-hide-tab-bar > /dev/null
capture
frame=$(box "$BORDER_PX")
"$UMBRIEL" msg column-show-tab-bar > /dev/null

for position in top bottom left right; do
  for attach in framed joined; do
    framed=false
    [[ $attach == framed ]] && framed=true
    sed -i "s/^position = .*/position = \"$position\"/; s/^framed = .*/framed = $framed/" "$UMBRIEL_CONFIG"
    "$UMBRIEL" msg config-reload > /dev/null
    capture
    read -r bx by bw bh <<< "$(box "$BAR_PX")"
    read -r x y w h <<< "$(box "$TAB_PX")"
    # Between the bar and the tab a framed bar leaves nothing, and a joined one leaves the border.
    space=0
    [[ $attach == joined ]] && space=4
    case $position in
      top) ok=$((by + bh + space == y)) ;;
      bottom) ok=$((y + h + space == by)) ;;
      left) ok=$((bx + bw + space == x)) ;;
      right) ok=$((x + w + space == bx)) ;;
    esac
    if ((!ok)); then
      echo "$attach $position bar is not ${space}px from its tab: bar $bx,$by ${bw}x$bh, tab $x,$y ${w}x$h"
      exit 1
    fi
    if [[ $attach == framed && $(box "$BORDER_PX") != "$frame" ]]; then
      echo "$position: the border covers $(box "$BORDER_PX"), not the plain window's $frame"
      exit 1
    fi
    if [[ $("$UMBRIEL_PIXEL_PROBE" "$FRAME" count "$BACKING_PX") != 0 ]]; then
      echo "$attach $position: the bar's background shows around its only tab"
      exit 1
    fi
  done
done

"$UMBRIEL" msg column-hide-tab-bar > /dev/null
capture
if [[ $(box "$BORDER_PX") != "$frame" || $("$UMBRIEL_PIXEL_PROBE" "$FRAME" count "$BAR_PX") != 0 ]]; then
  echo "hiding a joined bar left the border at $(box "$BORDER_PX"), not $frame"
  exit 1
fi

# A 3px border ends between two pixels at this scale, so whatever is under its edge shows through: the tab, not the bar.
"$UMBRIEL" msg column-show-tab-bar > /dev/null
sed -i 's/^border_width = .*/border_width = 3/; s/^framed = .*/framed = false/' "$UMBRIEL_CONFIG"
printf '\n[output.HEADLESS-1]\nscale = 1.5\n' >> "$UMBRIEL_CONFIG"
for position in top bottom left right; do
  sed -i "s/^position = .*/position = \"$position\"/" "$UMBRIEL_CONFIG"
  "$UMBRIEL" msg config-reload > /dev/null
  capture
  if [[ $("$UMBRIEL_PIXEL_PROBE" "$FRAME" count "$BACKING_BLEND_PX") != 0 ]]; then
    echo "$position: the bar's background shows between the tab and its border at a fractional scale"
    exit 1
  fi
done

echo "framed and joined bars met their window on every edge, and hiding the bar gave the border back"
