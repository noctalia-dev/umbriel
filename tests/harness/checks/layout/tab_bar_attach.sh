#!/usr/bin/env bash
# A joined bar meets its window's border along a straight seam, and a framed bar sits inside the border, so a tab group's
# frame matches a plain window's. Their slots touch, on screen and under the pointer, and no edge shows what is behind.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly POINTER="${UMBRIEL_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly FRAME="$UMBRIEL_RUNTIME_DIR/frame.png"
readonly BAR_PX='r > 0.9 && g < 0.1 && b < 0.1'
readonly BORDER_PX='b > 0.9 && r < 0.1 && g < 0.1'
# Only the backdrop has green. The border's own antialiasing leaves a trace of it in a square corner.
readonly BEHIND_PX='g > 0.1'

cat >> "$UMBRIEL_CONFIG" <<'EOC'

[animation]
enabled = false

[layout]
  gap = 20

[layout.tabs]
default_display = "tabbed"

[layout.scrolling]
default_extent_fraction = 0.5

[appearance]
border_width = 4
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false
softness = 10
offset_x = 0
offset_y = 0

[appearance.tab_bar]
attach = "none"
position = "top"
title_format = ""
height = 24
gap = 5
tab_gap = 60
corner_radius = 8

[colors]
backdrop = "#00FF00FF"
shadow = "#000000FF"

[colors.border]
focused = "#0000FFFF"
unfocused = "#0000FFFF"

[colors.tab_bar]
active = "#FF0000FF"
background = "#FF0000FF"
EOC

# Set `key = value` in the configuration.
configure() { sed -i "s/^$1 = [^#]*/$1 = $2 /" "$UMBRIEL_CONFIG"; }
capture() {
  "$UMBRIEL" msg config-reload > /dev/null
  "$UMBRIEL" settle
  grim "$FRAME"
}
box() { "$UMBRIEL_PIXEL_PROBE" "$FRAME" bbox "$1"; }
count() { "$UMBRIEL_PIXEL_PROBE" "$FRAME" count "$@"; }
fail() {
  echo "$attach $position: $1"
  exit 1
}
# The bar's box into bx by bw bh, and the border's into x y w h.
measure() {
  read -r bx by bw bh <<< "$(box "$BAR_PX")"
  read -r x y w h <<< "$(box "$BORDER_PX")"
}
# What shows along the seam, away from the corners, in a strip of `$1` pixels on either side of the bar's inner edge.
seam() {
  case $position in
    top) echo "100x$((2 * $1))+$((bx + 60))+$((by + bh - $1))" ;;
    bottom) echo "100x$((2 * $1))+$((bx + 60))+$((by - $1))" ;;
    left) echo "$((2 * $1))x100+$((bx + bw - $1))+$((by + 60))" ;;
    right) echo "$((2 * $1))x100+$((bx - $1))+$((by + 60))" ;;
  esac
}
# The pixels that show the backdrop in the border's corner `$1` `$2` (0 for left or top, 1 for right or bottom), in a
# square of `$3`.
corner() { count "$BEHIND_PX" "${3}x$3+$((x + $1 * (w - $3)))+$((y + $2 * (h - $3)))"; }
# The border's corners beside the bar: the two a joined bar meets, and those a framed bar fills.
seam_corners() {
  case $position in
    top) echo "0 0 1 0" ;;
    bottom) echo "0 1 1 1" ;;
    left) echo "0 0 0 1" ;;
    right) echo "1 0 1 1" ;;
  esac
}

"$UMBRIEL" msg config-reload > /dev/null
opened=0
for title in one two; do
  FILL_COLOR=0xFF000000 RESIZE_FILL_COLOR=0xFF000000 "$CLIENT" "$title" 300 200 > /dev/null 2>&1 &
  opened=$((opened + 1))
  for _ in $(seq 80); do
    [[ $("$UMBRIEL" windows --json | jq length) == "$opened" ]] && break
    sleep 0.05
  done
  "$UMBRIEL" settle
done
"$UMBRIEL" msg window-consume-left > /dev/null

"$UMBRIEL" msg column-hide-tab-bar > /dev/null
capture
plain=$(box "$BORDER_PX")
"$UMBRIEL" msg column-show-tab-bar > /dev/null

# The backdrop left between two slots: none of an attached bar, and tab_gap of any other, even against its window.
while read -r attach gap between; do
  position=top
  configure attach "\"$attach\""
  configure gap "$gap"
  configure corner_radius 0
  capture
  measure
  shown=$(count "$BEHIND_PX" "${bw}x1+$bx+$((by + 12))")
  ((shown == between)) || fail "with gap $gap the slots are ${shown}px apart, not $between"
done << 'EOC'
none 0 60
joined 5 0
none 0 60
framed 5 0
none 5 60
EOC

# A press just inside the second slot, where a bar that is not attached has space between its slots.
shown_tab() { "$UMBRIEL" windows --json | jq -r '.[] | select(.tab_hidden | not) | .title'; }
for attach in joined framed; do
  configure attach "\"$attach\""
  capture
  measure
  "$POINTER" 1280 720 move $((bx + 5)) $((by + 12)) click 272
  "$UMBRIEL" settle
  first=$(shown_tab)
  "$POINTER" 1280 720 move $((bx + bw / 2 + 5)) $((by + 12)) click 272
  "$UMBRIEL" settle
  [[ $(shown_tab) != "$first" ]] || fail "a click at the second slot's start did not select it"
done

for position in top bottom left right; do
  configure position "\"$position\""
  for attach in joined framed; do
    configure attach "\"$attach\""
    configure corner_radius 0
    capture
    measure
    # A joined bar lies against the border's outside, and a framed one fills the border's inner edge.
    case $attach-$position in
      joined-top) meets=$((by + bh == y)) ;;
      joined-bottom) meets=$((by == y + h)) ;;
      joined-left) meets=$((bx + bw == x)) ;;
      joined-right) meets=$((bx == x + w)) ;;
      framed-top) meets=$((by == y + 4)) ;;
      framed-bottom) meets=$((by + bh == y + h - 4)) ;;
      framed-left) meets=$((bx == x + 4)) ;;
      framed-right) meets=$((bx + bw == x + w - 4)) ;;
    esac
    ((meets)) || fail "the bar at $bx,$by ${bw}x$bh does not meet the window in the border at $x,$y ${w}x$h"
    [[ $attach == joined || "$x $y $w $h" == "$plain" ]] || fail "the border is at $x,$y ${w}x$h, not the plain $plain"
    (($(count "$BEHIND_PX" "$(seam 8)") == 0)) || fail "the backdrop shows at the seam"

    # A bar of either thickness keeps its outer corners round, and a joined one its seam straight.
    for height in 3 40; do
      configure height "$height"
      configure corner_radius 20
      capture
      measure
      for edges in "0 0" "1 0" "0 1" "1 1"; do
        read -r cx cy <<< "$edges"
        square=0
        [[ $attach == joined && " $(seam_corners | xargs -n2 | tr '\n' ',')" == *"$edges"* ]] && square=1
        shown=$(corner "$cx" "$cy" 12)
        ((square ? shown == 0 : shown > 0)) || fail "${height}px bar: $shown backdrop pixels in corner $edges"
      done
      if [[ $attach == joined ]]; then
        ((bw >= w - 4 || bh >= h - 4)) || fail "the ${height}px bar ${bw}x$bh does not span its border ${w}x$h"
        bar_px=$(count "$BAR_PX" "$((bw))x$((bh))+$bx+$by")
        ((bar_px < bw * bh)) || fail "the ${height}px bar's outer corners are square"
      fi
    done
    # The fill runs under the border's inner curve, which is antialiased too.
    if [[ $attach == framed ]]; then
      read -r cx cy _ <<< "$(seam_corners)"
      inner="8x8+$((x + 6 + cx * (w - 20)))+$((y + 6 + cy * (h - 20)))"
      (($(count "$BEHIND_PX" "$inner") == 0)) || fail "the backdrop shows inside the bar's corner"
    fi
    configure height 24

    # A 3px border ends between two pixels at this scale.
    configure corner_radius 0
    configure border_width 3
    printf '\n[output.HEADLESS-1]\nscale = 1.5\n' >> "$UMBRIEL_CONFIG"
    capture
    measure
    (($(count "$BEHIND_PX" "$(seam 8)") == 0)) || fail "the backdrop shows at the seam at a fractional scale"
    sed -i '/^\[output.HEADLESS-1\]/,$d' "$UMBRIEL_CONFIG"
    configure border_width 4

    # Nothing of the bar runs on under a border that would show it.
    configure focused '"#0000FF40"'
    capture
    measure
    mixed=$(count 'r > 0.05 && r < 0.9' "$(seam 8)")
    ((mixed == 0)) || fail "$mixed pixels of the bar show through its border"
    configure focused '"#0000FFFF"'
  done
done

position=top
configure position '"top"'
sed -i '/^\[appearance.shadow\]/,/^$/s/^enabled = .*/enabled = true/' "$UMBRIEL_CONFIG"
for attach in joined framed; do
  configure attach "\"$attach\""
  capture
  measure
  top=$((by < y ? by : y))
  read -r _ green _ <<< "$("$UMBRIEL_PIXEL_PROBE" "$FRAME" pixel $((x + w / 2)) $((top - 3)))"
  ((green < 250)) || fail "the shadow does not reach past the bar"
done
sed -i '/^\[appearance.shadow\]/,/^$/s/^enabled = .*/enabled = false/' "$UMBRIEL_CONFIG"

"$UMBRIEL" msg column-hide-tab-bar > /dev/null
capture
[[ $(box "$BORDER_PX") == "$plain" && $(count "$BAR_PX") == 0 ]] || fail "hiding the bar left the border at $(box "$BORDER_PX")"

echo "joined and framed bars met their window on every edge, and hiding the bar gave the border back"
