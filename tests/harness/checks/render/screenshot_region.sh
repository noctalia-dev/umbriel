#!/usr/bin/env bash
# harness: outputs=2
# A rotated, scaled output shows the activation frame in frozen mode and the confirmation frame in live mode.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[output.HEADLESS-1]
mode = "1280x720"
position = [0, 0]
[output.HEADLESS-2]
mode = "1920x1080"
transform = "90"
scale = 1.5
position = [1280, 0]
EOF
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle > /dev/null

await_image() {
  for ((tries=0; tries<200; tries++)); do
    [[ -f $1 ]] && break
    sleep 0.02
  done
  local size
  size=$("$UMBRIEL_PIXEL_PROBE" "$1" size)
  [[ $size == "$2" ]] || { echo "expected $2, got $size"; return 1; }
}

readonly IMAGE="$UMBRIEL_RUNTIME_DIR/region.png"
readonly PORTRAIT="$UMBRIEL_RUNTIME_DIR/portrait.png"
readonly LOG="$UMBRIEL_RUNTIME_DIR/marker.log"
"$UMBRIEL_LAYER_CLIENT" HEADLESS-2 0 overlay-layer > "$LOG" 2>&1 &
marker=$!
await_lines "$LOG" ready 1
"$UMBRIEL" msg screenshot-output HEADLESS-2 --pipe "cat > '$PORTRAIT.part' && mv '$PORTRAIT.part' '$PORTRAIT'" > /dev/null
await_image "$PORTRAIT" 1080x1920
[[ $("$UMBRIEL_PIXEL_PROBE" "$PORTRAIT" pixel 45 60) == '255 0 0' ]]
"$UMBRIEL" msg screenshot-region --pipe "touch '$IMAGE.cancelled'" > /dev/null
"$UMBRIEL_POINTER_CLIENT" 2000 1280 tap 1
"$UMBRIEL" msg screenshot-region --pipe "cat > '$IMAGE.part' && mv '$IMAGE.part' '$IMAGE'" > /dev/null
# Remove the marker while the frozen outputs cover it.
kill "$marker"
wait "$marker" || true
"$UMBRIEL" settle > /dev/null
# Ctrl+C must leave a piped selection open for the move and resize before Enter.
"$UMBRIEL_POINTER_CLIENT" 2000 1280 \
  move 940 40 press 272 move 1320 160 release 272 mod ctrl tap 46 mod none \
  move 1100 90 press 272 move 1120 100 release 272 \
  move 1340 170 press 272 move 1440 200 release 272 tap 28

# The 480 by 150 logical crop uses the higher scale on both sides of the seam.
await_image "$IMAGE" 720x225
[[ ! -e $IMAGE.cancelled ]]
[[ $("$UMBRIEL_PIXEL_PROBE" "$IMAGE" pixel 555 75) == '255 0 0' ]]

# Cover a green square with a red one. Uncover it after the drag but before confirmation.
readonly SAVED="$UMBRIEL_RUNTIME_DIR/saved.png"
cat >> "$UMBRIEL_CONFIG" <<EOF

[animation]
enabled = false

[screenshot]
freeze_screen = false
copy_to_clipboard = false
path = "$SAVED"
EOF
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle > /dev/null
readonly LIVE="$UMBRIEL_RUNTIME_DIR/live.png"
mkfifo "$UMBRIEL_RUNTIME_DIR/control"
exec {control}<>"$UMBRIEL_RUNTIME_DIR/control"
LAYER_CONTROL=1 "$UMBRIEL_LAYER_CLIENT" HEADLESS-2 0 overlay-layer <&"$control" > "$LOG.green" 2>&1 &
await_lines "$LOG.green" ready 1
echo 'color green ff00ff00' >&"$control"
await_lines "$LOG.green" 'done green' 1
"$UMBRIEL_LAYER_CLIENT" HEADLESS-2 0 overlay-layer > "$LOG.live" 2>&1 &
marker=$!
await_lines "$LOG.live" ready 1
"$UMBRIEL" msg screenshot-region --pipe "cat > '$LIVE.part' && mv '$LIVE.part' '$LIVE'" > /dev/null
"$UMBRIEL_POINTER_CLIENT" 2000 1280 move 960 60 press 272 move 1440 210 release 272
kill "$marker"
wait "$marker" || true
"$UMBRIEL" settle > /dev/null
"$UMBRIEL_POINTER_CLIENT" 2000 1280 tap 28
await_image "$LIVE" 720x225
color=$("$UMBRIEL_PIXEL_PROBE" "$LIVE" pixel 555 75)
[[ $color == '0 255 0' ]] || { echo "live selection missed the new marker, got $color"; exit 1; }

# Ctrl+C copies just this crop even when the configured destination is file only.
readonly COPY="$UMBRIEL_RUNTIME_DIR/copy.png"
"$UMBRIEL" msg screenshot-region > /dev/null
"$UMBRIEL_POINTER_CLIENT" 2000 1280 move 960 60 press 272 move 1440 210 release 272 mod ctrl tap 46 mod none
tries=0
until wl-paste --type image/png --no-newline > "$COPY" 2>/dev/null; do
  ((++tries < 200)) || { echo "Ctrl+C did not put a PNG on the clipboard"; exit 1; }
  sleep 0.02
done
await_image "$COPY" 720x225
[[ $("$UMBRIEL_PIXEL_PROBE" "$COPY" pixel 555 75) == '0 255 0' ]]
[[ ! -e $SAVED ]] || { echo "Ctrl+C also saved a file"; exit 1; }

# A resize handle extends past the frame. Grabbing its tip must resize the existing box.
"$UMBRIEL" config set screenshot.region_border_width 20.0 > /dev/null
readonly RESIZED="$UMBRIEL_RUNTIME_DIR/resized.png"
"$UMBRIEL" msg screenshot-region --pipe "cat > '$RESIZED.part' && mv '$RESIZED.part' '$RESIZED'" > /dev/null
"$UMBRIEL_POINTER_CLIENT" 2000 1280 \
  move 100 100 press 272 move 500 400 release 272 \
  move 522 250 press 272 move 552 260 release 272 tap 28
await_image "$RESIZED" 430x300

# A modifier reserves movement and resizing for modified drags. A plain drag inside replaces the box.
"$UMBRIEL" config set screenshot.region_modifier '"alt"' > /dev/null
readonly ADJUSTED="$UMBRIEL_RUNTIME_DIR/adjusted.png"
"$UMBRIEL" msg screenshot-region --pipe "cat > '$ADJUSTED.part' && mv '$ADJUSTED.part' '$ADJUSTED'" > /dev/null
"$UMBRIEL_POINTER_CLIENT" 2000 1280 \
  move 100 100 press 272 move 500 400 release 272 \
  move 150 150 press 272 move 350 300 release 272 \
  mod alt move 250 200 press 272 move 300 220 release 272 \
  move 380 240 press 273 move 420 260 release 273 \
  move 360 270 press 273 move 370 280 release 273 mod none tap 28
await_image "$ADJUSTED" 250x160

# A completed drag delivers the crop without a confirmation key.
"$UMBRIEL" config set screenshot.confirm_region false > /dev/null
readonly RELEASE="$UMBRIEL_RUNTIME_DIR/release.png"
"$UMBRIEL" msg screenshot-region --pipe "cat > '$RELEASE.part' && mv '$RELEASE.part' '$RELEASE'" > /dev/null
"$UMBRIEL_POINTER_CLIENT" 2000 1280 move 960 60 press 272 move 1440 210 release 272
await_image "$RELEASE" 720x225

# A menu keeps its grab while the selector consumes Escape and a drag starting outside the popup.
readonly MENU="$UMBRIEL_RUNTIME_DIR/menu.png"
readonly BAR="$UMBRIEL_RUNTIME_DIR/bar.log"
"$UMBRIEL_LAYER_CLIENT" HEADLESS-1 40 popup-on-release popup-color=0xFFFF00FF > "$BAR" 2>&1 &
await_events "$BAR" ready 1
"$UMBRIEL_POINTER_CLIENT" 2000 1280 move 640 20 click 272
await_events "$BAR" popup-mapped 1
"$UMBRIEL" settle > /dev/null
"$UMBRIEL" msg screenshot-region --pipe "cat > /dev/null" > /dev/null
"$UMBRIEL_POINTER_CLIENT" 2000 1280 tap 1
"$UMBRIEL" msg screenshot-region --pipe "cat > '$MENU.part' && mv '$MENU.part' '$MENU'" > /dev/null
"$UMBRIEL_POINTER_CLIENT" 2000 1280 move 580 140 press 272 move 780 10 release 272
await_image "$MENU" 200x130
[[ $("$UMBRIEL_PIXEL_PROBE" "$MENU" pixel 100 50) == '255 0 255' ]]
[[ $(events "$BAR" 'keyboard-key code=1 state=1') == 0 && $(events "$BAR" popup-done) == 0 ]]
"$UMBRIEL_POINTER_CLIENT" 2000 1280 move 580 140 click 272
await_events "$BAR" popup-done 1

# Cancellation returns input to the overview. A held press in the spread must keep its release even over the bar.
"$UMBRIEL_UNMAP_CLIENT" region-window 600 400 > "$UMBRIEL_RUNTIME_DIR/window.log" 2>&1 &
await_window region-window
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle > /dev/null
"$UMBRIEL" msg screenshot-region --pipe "cat > /dev/null" > /dev/null
"$UMBRIEL_POINTER_CLIENT" 2000 1280 tap 1
# Interrupt finger navigation without stranding the overview when the axis stop goes to the selector.
pointer_hold 2000 1280 move 640 360 axis vertical 120 -- axis-stop vertical
"$UMBRIEL" msg screenshot-region --pipe "cat > /dev/null" > /dev/null
pointer_release
"$UMBRIEL_POINTER_CLIENT" 2000 1280 tap 1
"$UMBRIEL" msg overview-open spread > /dev/null
"$UMBRIEL" settle > /dev/null
pointer_hold 2000 1280 move 640 360 press 274 -- move 640 20 release 274
if "$UMBRIEL" msg screenshot-region --pipe "cat > /dev/null" > /dev/null 2>&1; then
  echo "selection took over a held overview press"
  exit 1
fi
pointer_release
readonly SPREAD="$UMBRIEL_RUNTIME_DIR/spread.png"
"$UMBRIEL" msg screenshot-region --pipe "cat > '$SPREAD.part' && mv '$SPREAD.part' '$SPREAD'" > /dev/null
"$UMBRIEL_POINTER_CLIENT" 2000 1280 move 100 100 press 272 move 500 400 release 272
await_image "$SPREAD" 400x300
