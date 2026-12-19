#!/usr/bin/env bash
# The client can replace and clear its application icon without remapping.
set -euo pipefail
source "$(dirname "$UMBRIEL_HARNESS_LIB")/title_bar.sh"

cat >> "$UMBRIEL_CONFIG" <<'TOML'
[animation]
enabled = false
[appearance]
border_width = 0
outer_border_width = 0
[appearance.title_bar]
mode = "forced"
height = 40
[colors.title_bar]
background = "#000000FF"
background_unfocused = "#000000FF"
text = "#FFFFFFFF"
text_unfocused = "#FFFFFFFF"
[[window_rule]]
match.title = "^toplevel-icon-test$"
default_floating = true
default_floating_size_px = { width = 480, height = 300 }
default_position = { x = 100, y = 100, anchor = "top_left" }
TOML
"$UMBRIEL" msg config-reload >/dev/null
coproc ICON { exec "$UMBRIEL_TOPLEVEL_ICON_CLIENT" --render; }
title_bar_wait_box toplevel-icon-test 480x300+100+100
image=$UMBRIEL_RUNTIME_DIR/app-icon.png
magenta='r > 0.9 && b > 0.9 && g < 0.1'
cyan='r < 0.1 && b > 0.9 && g > 0.9'
expect_pixels() {
  "$UMBRIEL" settle
  grim "$image"
  local count
  count=$("$UMBRIEL_PIXEL_PROBE" "$image" count "$1" "$2")
  [[ $count == "$3" ]] || { echo "expected $3 matching pixels in $2, got $count"; exit 1; }
}
icon_command() {
  local ack
  printf '%s' "$1" >&"${ICON[1]}"
  read -r -t 5 ack <&"${ICON[0]}"
  [[ $ack == done ]]
}
expect_pixels "$magenta" 20x20+108+70 400
# A name or app ID without pixels must leave the title at the same position as an explicitly cleared icon.
icon_command c
icon_command a
expect_pixels "$magenta" 480x40+100+60 0
title_box() {
  "$UMBRIEL_PIXEL_PROBE" "$image" bbox 'r > 0.7 && g > 0.7 && b > 0.7' 240x40+100+60
}
cleared=$(title_box)
read -r left _ width _ <<< "$cleared"
(( left < 128 && width > 0 )) || { echo "title did not reclaim icon space: $cleared"; exit 1; }
icon_command i
expect_pixels "$magenta" 20x20+108+70 400
icon_command n
expect_pixels "$magenta" 480x40+100+60 0
[[ $(title_box) == "$cleared" ]] || { echo "name-only icon moved the title"; exit 1; }
icon_command i
sed -i '/^height = 40/a icon_align = "center"' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload >/dev/null
expect_pixels "$magenta" 20x20+330+70 400
expect_pixels "$magenta" 20x20+108+70 0
# Only two pixels remain between the centered icon's gap and the buttons. Even an ellipsis cannot fit.
sed -i '/^height = 40/a title_align = "right"\nbutton_padding = 100\nbutton_size = 28\nbutton_gap = 15' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload >/dev/null
expect_pixels 'r > 0.5 && g > 0.5 && b > 0.5' 20x40+351+60 0
sed -i '/^title_align =/d; /^button_padding =/d; /^button_size =/d; /^button_gap =/d' "$UMBRIEL_CONFIG"
sed -i '/^height = 40/a show_app_icon = false' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload >/dev/null
expect_pixels "$magenta" 480x40+100+60 0
icon_command r
expect_pixels "$cyan" 480x40+100+60 0
sed -i '/^show_app_icon/d' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload >/dev/null
expect_pixels "$cyan" 20x20+330+70 400
icon_command i
expect_pixels "$magenta" 20x20+330+70 400
# A window rule takes precedence over the global settings, including an explicit false.
echo 'title_bar_show_app_icon = false' >> "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload >/dev/null
expect_pixels "$magenta" 480x40+100+60 0
sed -i '/^title_bar_show_app_icon/c title_bar_icon_align = "right"' "$UMBRIEL_CONFIG"
sed -i '/^height = 40/a button_position = "left"' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload >/dev/null
expect_pixels "$magenta" 20x20+552+70 400
sed -i '/^title_bar_icon_align/d' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload >/dev/null
icon_command s
expect_pixels "$magenta" 20x20+330+70 400
icon_command m
expect_pixels "$cyan" 20x20+330+70 400
# An unsupported image clears stale pixels. A usable smaller image must still win over an unsupported exact match.
icon_command u
expect_pixels "$cyan" 480x40+100+60 0
icon_command b
expect_pixels "$cyan" 20x20+330+70 400
# The icon must leave the title bar's drag target intact.
read -r width height < <("$UMBRIEL" outputs --json | jq -r '.[0].logical_size | "\(.width) \(.height)"')
"$UMBRIEL_POINTER_CLIENT" "$width" "$height" move 340 80 press 272 move 380 100 release 272
title_bar_wait_box toplevel-icon-test 480x300+140+120
expect_pixels "$cyan" 20x20+370+90 400
icon_command n
expect_pixels "$cyan" 480x40+140+80 0
icon_command r
expect_pixels "$cyan" 20x20+370+90 400
icon_command c
expect_pixels "$cyan" 480x40+140+80 0

# Destroy the client while the clock is frozen. The closing snapshot must own its icon.
icon_command r
sed -i 's/^enabled = false/enabled = true/' "$UMBRIEL_CONFIG"
cat >> "$UMBRIEL_CONFIG" <<'TOML'
[animation.windows_out]
enabled = true
style = "fade"
duration_ms = 1000
curve = "linear"
TOML
"$UMBRIEL" msg config-reload >/dev/null
"$UMBRIEL" settle
"$UMBRIEL" clock-freeze
control=${ICON[1]}
exec {control}>&-
title_bar_wait_absent toplevel-icon-test
grim "$image"
[[ $("$UMBRIEL_PIXEL_PROBE" "$image" count "$cyan" 20x20+370+90) == 400 ]] || { echo "closing icon missing"; exit 1; }
"$UMBRIEL" clock-advance 1100
expect_pixels "$cyan" 480x40+140+80 0
"$UMBRIEL" clock-resume
