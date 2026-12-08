#!/usr/bin/env bash
# Dwindle and Master maximize with covered_tiles = "hide": the covered tiles fade out while the maximized tile grows
# over them and back in while it shrinks, so a translucent maximized tile shows the backdrop rather than them.
# Maximize-to-edges hides them the same way, ending the cover shows them, and switching back to "draw" draws them again.
# With opaque_fullscreen = false a fullscreen tile hides them too.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
readonly FRAME="$UMBRIEL_RUNTIME_DIR/tile-maximize-hide.png"

capture_config
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[colors]
backdrop = "#FFFFFFFF"
[layout]
mode = "dwindle"
gap = 20
covered_tiles = "hide"
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

focus() { "$UMBRIEL" msg window-focus "$(window_by_title "$1" | jq -r .id)" > /dev/null; }
visible() { "$UMBRIEL" windows --json | jq -c '[.[] | select(.visible) | .title] | sort'; }
expect() {
  [[ $2 == "$3" ]] || { echo "$1: got $2, expected $3"; exit 1; }
}
# The colour at the centre of the covered tile's box: yellow from the tile, or white from the backdrop, each behind the
# translucent dark red maximized tile once it has grown there.
probe_under() {
  grim "$FRAME"
  "$UMBRIEL_PIXEL_PROBE" "$FRAME" pixel $((under_x + under_w / 2)) $((under_y + under_h / 2))
}
expect_under() {
  local red green blue
  read -r red green blue <<< "$(probe_under)"
  case $2 in
    drawn) ((green > 100 && blue < 40)) || { echo "$1: covered tile not drawn: rgb=($red, $green, $blue)"; exit 1; } ;;
    hidden) ((blue > 100)) || { echo "$1: covered tile drawn: rgb=($red, $green, $blue)"; exit 1; } ;;
  esac
}

# The output is 1280x720: under takes the left half, glass the right half.
FILL_COLOR=0xFFFFFF00 FOLLOW_CONFIGURES=1 "$UMBRIEL_UNMAP_CLIENT" under 400 300 > "$UMBRIEL_RUNTIME_DIR/under.log" 2>&1 &
await_window under
FILL_COLOR=0x80800000 FOLLOW_CONFIGURES=1 "$UMBRIEL_UNMAP_CLIENT" glass 400 300 > "$UMBRIEL_RUNTIME_DIR/glass.log" 2>&1 &
await_window glass
focus glass
"$UMBRIEL" settle
read -r under_x under_y under_w under_h < <(window_by_title under | jq -r '"\(.x) \(.y) \(.w) \(.h)"')

# Halfway through a 2000 ms linear motion, under is half faded where glass has not reached, yellow at half alpha over
# the white backdrop; once grown it is hidden, and halfway through the shrink it is half faded back in.
for key in animation animation.windows_move animation.windows_resize; do
  "$UMBRIEL" config set "$key.curve" '"linear"' > /dev/null
  "$UMBRIEL" config set "$key.duration_ms" 2000 > /dev/null
done
"$UMBRIEL" config set animation.enabled true > /dev/null
"$UMBRIEL" settle
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" clock-advance 1 > /dev/null
"$UMBRIEL" clock-advance 999 > /dev/null
grim "$FRAME"
assert_region_rgb "$FRAME" 20x20+60+620 255 255 127 "under half faded out where glass has not reached"
"$UMBRIEL" clock-advance 3000 > /dev/null
"$UMBRIEL" settle
expect "visible windows once grown" "$(visible)" '["glass"]'
expect_under "once grown" hidden
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" clock-advance 1 > /dev/null
"$UMBRIEL" clock-advance 999 > /dev/null
grim "$FRAME"
assert_region_rgb "$FRAME" 20x20+60+620 255 255 127 "under half faded in while glass shrinks"
"$UMBRIEL" clock-advance 3000 > /dev/null
"$UMBRIEL" clock-resume > /dev/null
"$UMBRIEL" config unset --all > /dev/null
"$UMBRIEL" settle
expect "visible windows after the shrink" "$(visible)" '["glass","under"]'
expect_under "after the shrink" drawn

# Without motion the covered tile hides at once.
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" settle
expect_under "tile maximize" hidden

# Switching back to "draw" draws it under the maximized tile again, and "hide" hides it again.
"$UMBRIEL" config set layout.covered_tiles '"draw"' > /dev/null
"$UMBRIEL" settle
expect "visible windows when drawn" "$(visible)" '["glass"]'
expect_under "covered_tiles = draw" drawn
"$UMBRIEL" config set layout.covered_tiles '"hide"' > /dev/null
"$UMBRIEL" settle
expect_under "covered_tiles = hide again" hidden

# Maximize-to-edges hides it the same way, and focusing it ends the cover and shows it.
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" msg window-toggle-maximize-to-edges > /dev/null
"$UMBRIEL" settle
expect "edges maximize" "$(window_by_title glass | jq -c .maximized_to_edges)" true
expect_under "edges maximize" hidden
focus under
"$UMBRIEL" settle
expect "edges maximize after focus moved" "$(window_by_title glass | jq -c .maximized_to_edges)" false
expect "visible windows after focus moved" "$(visible)" '["glass","under"]'
grim "$FRAME"
assert_region_rgb "$FRAME" 20x20+$((under_x + under_w / 2))+$((under_y + under_h / 2)) 255 255 0 "under after focus moved"

"$UMBRIEL" config set appearance.opaque_fullscreen false > /dev/null
focus glass
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
"$UMBRIEL" settle
expect_under "translucent fullscreen" hidden
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
"$UMBRIEL" settle
expect_under "after fullscreen" drawn

echo "covered_tiles = hide fades covered tiles out while the maximized tile grows and back in while it shrinks, hides them under an edges maximize, and under a translucent fullscreen tile, shows them when the cover ends, and follows a switch to draw"
