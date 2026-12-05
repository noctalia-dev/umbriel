#!/usr/bin/env bash
# animation.dim_unfocused darkens an unfocused window toward black rather than letting what lies behind it show
# through. The shade fades with the focus change, leaves the window's popups bright, still applies at once when
# animation or the table is disabled, leaves no shade after unmap, blacks out at dim = 1.0 without stalling frame
# callbacks, and goes away at dim = 0.0.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
readonly FRAME="$UMBRIEL_RUNTIME_DIR/shade.png"

cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[animation]
enabled = true
curve = "linear"
[animation.windows_in]
enabled = false
[animation.windows_out]
enabled = false
[animation.windows_move]
enabled = false
[animation.border]
enabled = false
[animation.dim_unfocused]
enabled = true
dim = 0.5
duration_ms = 1000
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
[appearance.title_bar]
mode = "off"
[appearance.shadow]
enabled = false
[appearance.blur]
enabled = false

[[window_rule]]
match.title = "^(popup-focus-regression|shade-white|shade-opaque|shade-home)$"
default_floating = true
[[window_rule]]
match.title = "^popup-focus-regression$"
default_position = { x = 0, y = 0, anchor = "top_left" }
[[window_rule]]
match.title = "^(shade-white|shade-opaque)$"
default_floating_size_px = { width = 300, height = 200 }
default_position = { x = 400, y = 200, anchor = "top_left" }
[[window_rule]]
match.title = "^shade-home$"
default_floating_size_px = { width = 200, height = 150 }
default_position = { x = 900, y = 450, anchor = "top_left" }
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

# A 1260x700 #5577AA window at the output origin, whose popup is #EEAA33 at (20, 20) to (140, 100). The popup opens
# before the window loses focus, so the shade arrives in a content tree that already holds it. The window then stays
# unfocused below the others. Not `umbriel settle`: this client acks configures without committing.
mkfifo "$UMBRIEL_RUNTIME_DIR/popup.fifo"
"$UMBRIEL_POPUP_CLIENT" --popup-on-stdin < "$UMBRIEL_RUNTIME_DIR/popup.fifo" > "$UMBRIEL_RUNTIME_DIR/popup.log" 2>&1 &
exec {popup_fd}> "$UMBRIEL_RUNTIME_DIR/popup.fifo"
await_lines "$UMBRIEL_RUNTIME_DIR/popup.log" ready 1
echo popup >&"$popup_fd"
await_lines "$UMBRIEL_RUNTIME_DIR/popup.log" popup-mapped 1
FILL_COLOR=0xFFFFFFFF "$UMBRIEL_UNMAP_CLIENT" shade-white 300 200 > "$UMBRIEL_RUNTIME_DIR/white.log" 2>&1 &
await_window shade-white
FILL_COLOR=0xFF00FF00 "$UMBRIEL_UNMAP_CLIENT" shade-home 200 150 > "$UMBRIEL_RUNTIME_DIR/home.log" 2>&1 &
await_window shade-home
white=$(window_by_title shade-white | jq -r .id)
home=$(window_by_title shade-home | jq -r .id)

focus() { "$UMBRIEL" msg window-focus "$1" > /dev/null; }
shot() { grim "$FRAME"; }
assert_pixel() { assert_region_rgb "$FRAME" "10x10+$1+$2" "$3" "$4" "$5" "$6"; }

"$UMBRIEL" clock-freeze > /dev/null
focus "$white"
"$UMBRIEL" clock-advance 2000 > /dev/null
shot
assert_pixel 545 295 255 255 255 'focused window stays bright'
assert_pixel 195 495 43 60 85 'unfocused window darkens by dim'
assert_pixel 75 55 238 170 51 'popup of an unfocused window stays bright'

focus "$home"
shot
assert_pixel 545 295 255 255 255 'losing focus starts from full brightness'
"$UMBRIEL" clock-advance 500 > /dev/null
shot
read -r r g b < <("$UMBRIEL_PIXEL_PROBE" "$FRAME" mean 10x10+545+295)
if (( r <= 140 || r >= 240 || g < r - 2 || g > r + 2 || b < r - 2 || b > r + 2 )); then
  echo "shade did not fade toward black with the focus change: got $r $g $b"
  exit 1
fi
"$UMBRIEL" clock-advance 1000 > /dev/null
shot
assert_pixel 545 295 128 128 128 'unfocused window darkens toward black, not toward what lies behind it'

focus "$white"
"$UMBRIEL" clock-advance 1000 > /dev/null
shot
assert_pixel 545 295 255 255 255 'refocused window returns to full brightness'

# The master switch drops the fade, not the shade.
sed -i '/^\[animation\]$/,/^curve = /s/^enabled = true$/enabled = false/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
focus "$home"
shot
assert_pixel 545 295 128 128 128 'without animation the shade applies at once'
focus "$white"
shot
assert_pixel 545 295 255 255 255 'without animation focus clears the shade at once'

# This client unmaps on a close request but keeps its toplevel. Its shade must leave with it, uncovering the shaded
# window below rather than staying behind over it.
focus "$home"
"$UMBRIEL" msg window-close "$white" > /dev/null
await_lines "$UMBRIEL_RUNTIME_DIR/white.log" unmapped 1
for _ in $(seq 80); do
  shot
  assert_pixel 545 295 43 60 85 unmapped > /dev/null && break
  sleep 0.025
done
assert_pixel 545 295 43 60 85 'an unmapped window leaves no shade behind'

# At dim = 1.0 an unfocused opaque window turns black, but the shade must not count as an opaque cover that culls
# the surface underneath and leaves the client waiting forever for a frame callback.
sed -i '/^\[animation\.dim_unfocused\]$/,/^duration_ms = /s/^dim = 0\.5$/dim = 1.0/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
mkfifo "$UMBRIEL_RUNTIME_DIR/repaint.fifo"
exec {repaint_fd}<> "$UMBRIEL_RUNTIME_DIR/repaint.fifo"
OPAQUE_BUFFER=1 REPAINT_ON_STDIN=1 FILL_COLOR=0xFFFFFFFF "$UMBRIEL_UNMAP_CLIENT" shade-opaque 300 200 \
  <&"$repaint_fd" > "$UMBRIEL_RUNTIME_DIR/opaque.log" 2>&1 &
await_window shade-opaque
focus "$home"
shot
assert_pixel 545 295 0 0 0 'dim = 1.0 turns an unfocused window black'
echo R >&"$repaint_fd"
await_lines "$UMBRIEL_RUNTIME_DIR/opaque.log" repainted 1

# Disabling the table drops the fade, not the shade.
sed -i '/^\[animation.dim_unfocused\]$/,/^duration_ms = /s/^enabled = true$/enabled = false/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
shot
assert_pixel 195 495 0 0 0 'disabling dim_unfocused keeps the shade'

# dim = 0.0 removes the shade from windows that are already unfocused.
sed -i '/^\[animation\.dim_unfocused\]$/,/^duration_ms = /s/^dim = 1\.0$/dim = 0.0/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
shot
assert_pixel 195 495 85 119 170 'dim = 0.0 removes the shade'
echo "unfocused windows darken toward black by dim, fade with focus, keep popups bright, unshade on unmap, keep frame callbacks at dim = 1.0, and clear at dim = 0.0"
