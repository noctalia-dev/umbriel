#!/usr/bin/env bash
# A protected layer surface, its subsurface and popup, its closing image, and its
# overview wallpaper copy stay out of captures, which show the window below. A
# reload while the surface is unmapped applies when it maps again.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
capture_config
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[[layer_rule]]
match.namespace = "^umbriel-output-restore-regression$"
block_capture = false
[[window_rule]]
match.title = "^below$"
default_floating = true
default_floating_size_px = { width = 1280, height = 720 }
default_position = { x = 0, y = 0, anchor = "top_left" }
CONFIG
"$UMBRIEL" msg config-reload > /dev/null
readonly IMAGE="$UMBRIEL_RUNTIME_DIR/layer-capture.png"
readonly MAGENTA='r>0.9&&b>0.9&&g<0.1'
mapped_layers() {
  local tries=0
  until [[ $("$UMBRIEL" layers --json | jq '[.[] | select(.mapped)] | length') == "$1" ]]; do
    ((++tries < 100)) || { echo "expected $1 mapped layers"; "$UMBRIEL" layers; return 1; }
    sleep 0.05
  done
}
magenta() {
  grim "$IMAGE"
  "$UMBRIEL_PIXEL_PROBE" "$IMAGE" count "$MAGENTA" "$1"
}

FOLLOW_CONFIGURES=1 FILL_COLOR=0xFF00FF00 "$UMBRIEL_UNMAP_CLIENT" below 1280 720 > "$UMBRIEL_RUNTIME_DIR/below.log" 2>&1 &
await_window below
mkfifo "$UMBRIEL_RUNTIME_DIR/overlay"
exec 7<> "$UMBRIEL_RUNTIME_DIR/overlay"
LAYER_CONTROL=1 "$UMBRIEL_LAYER_CLIENT" HEADLESS-1 0 overlay-layer popup-on-release popup-color=0xFFFF00FF \
  <&7 > "$UMBRIEL_RUNTIME_DIR/overlay.log" 2>&1 &
overlay_pid=$!
await_events "$UMBRIEL_RUNTIME_DIR/overlay.log" ready 1 "the overlay"
echo 'color main FFFF00FF' >&7
await_lines "$UMBRIEL_RUNTIME_DIR/overlay.log" 'done main' 1
# The 200x200 subsurface is moved clear of the surface, so it shows on its own.
echo 'child-color child FFFF00FF' >&7
await_lines "$UMBRIEL_RUNTIME_DIR/overlay.log" 'done child' 1
echo 'child-move move 300 0' >&7
await_lines "$UMBRIEL_RUNTIME_DIR/overlay.log" 'done move' 1
echo 'unmap hide' >&7
mapped_layers 0
capture_set_protection true
echo 'map show' >&7
mapped_layers 1
"$UMBRIEL" settle > /dev/null
capture_assert_hidden "$IMAGE"
capture_set_protection false
# The 80x80 popup opens one pixel below the click, past the surface's bottom edge.
"$UMBRIEL_POINTER_CLIENT" 1280 720 move 100 150 click 272 > /dev/null
await_events "$UMBRIEL_RUNTIME_DIR/overlay.log" popup-mapped 1 "the popup"
"$UMBRIEL" settle > /dev/null
((($(magenta 200x200+0+0)) > 10000)) || { echo "unprotected surface missing from capture"; exit 1; }
((($(magenta 200x200+300+0)) > 10000)) || { echo "unprotected subsurface missing from capture"; exit 1; }
((($(magenta 80x20+100+205)) > 1000)) || { echo "unprotected popup missing from capture"; exit 1; }

capture_set_protection true
"$UMBRIEL" settle > /dev/null
capture_assert_hidden "$IMAGE"
# No black box: capture shows the window under the surface.
green=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" count 'g>0.9&&r<0.1&&b<0.1' 100x100+50+50)
((green == 10000)) || { echo "window below the protected surface not captured: $green"; exit 1; }
# The popup stays open across the reload and follows the toggle in both directions.
capture_set_protection false
"$UMBRIEL" settle > /dev/null
((($(magenta 80x20+100+205)) > 1000)) || { echo "unprotected popup missing after reload"; exit 1; }
capture_set_protection true
"$UMBRIEL" settle > /dev/null
capture_assert_hidden "$IMAGE"

# The closing fade copies the surface; hold each transition at its start. An
# unprotected witness at x=600 shows the copy reaches capture at all.
mkfifo "$UMBRIEL_RUNTIME_DIR/witness"
exec 8<> "$UMBRIEL_RUNTIME_DIR/witness"
LAYER_CONTROL=1 "$UMBRIEL_LAYER_CLIENT" HEADLESS-1 0 overlay-layer <&8 > "$UMBRIEL_RUNTIME_DIR/witness.log" 2>&1 &
witness_pid=$!
await_events "$UMBRIEL_RUNTIME_DIR/witness.log" ready 1 "the witness"
echo 'margins place 0 0 0 600' >&8
await_lines "$UMBRIEL_RUNTIME_DIR/witness.log" 'done place' 1
echo 'color main FFFF00FF' >&8
await_lines "$UMBRIEL_RUNTIME_DIR/witness.log" 'done main' 1
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[animation.layers]
enabled = true
duration_ms = 5000
CONFIG
sed -i '0,/enabled = false/s//enabled = true/' "$UMBRIEL_CONFIG"
capture_set_protection false
"$UMBRIEL" settle > /dev/null
"$UMBRIEL" clock-freeze > /dev/null
kill "$witness_pid"
mapped_layers 1
"$UMBRIEL" clock-advance 1 > /dev/null
((($(magenta 200x200+600+0)) > 10000)) || { echo "unprotected closing image missing from capture"; exit 1; }
"$UMBRIEL" clock-advance 6000 > /dev/null
capture_set_protection true
kill "$overlay_pid"
mapped_layers 0
"$UMBRIEL" clock-advance 1 > /dev/null
capture_assert_hidden "$IMAGE"
"$UMBRIEL" clock-advance 6000 > /dev/null
"$UMBRIEL" clock-resume > /dev/null
# Animations go off again: the bottom layer would otherwise fade in for 5s.
sed -i '0,/enabled = true/s//enabled = false/' "$UMBRIEL_CONFIG"

# Overview workspace previews copy bottom-layer surfaces.
mkfifo "$UMBRIEL_RUNTIME_DIR/bottom"
exec 9<> "$UMBRIEL_RUNTIME_DIR/bottom"
LAYER_CONTROL=1 "$UMBRIEL_LAYER_CLIENT" HEADLESS-1 0 bottom-layer <&9 > "$UMBRIEL_RUNTIME_DIR/bottom.log" 2>&1 &
await_events "$UMBRIEL_RUNTIME_DIR/bottom.log" ready 1 "the bottom layer"
echo 'color main FFFF00FF' >&9
await_lines "$UMBRIEL_RUNTIME_DIR/bottom.log" 'done main' 1
# A reload closes the overview, so each state opens it afresh.
capture_set_protection false
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle > /dev/null
((($(magenta 1280x720+0+0)) > 1000)) || { echo "unprotected overview copy missing from capture"; exit 1; }
capture_set_protection true
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle > /dev/null
capture_assert_hidden "$IMAGE"
# The window's card proves the overview is open in the protected frame.
read -r _ _ w _ < <("$UMBRIEL_PIXEL_PROBE" "$IMAGE" bbox 'g>0.9&&r<0.1&&b<0.1')
((w > 0 && w < 1280)) || { echo "overview not shown at zoom: $w"; exit 1; }
echo 'layer surface, subsurface, popup, closing image, and overview copy hidden from capture'
