#!/usr/bin/env bash
# Synthetic wlr_cursor swipe events exercise the real three-finger handlers, including direct manipulation.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
readonly IMAGE="$UMBRIEL_RUNTIME_DIR/gesture.png"
workspace_reveal_config
"$UMBRIEL" msg config-reload > /dev/null
for n in 1 2 3; do
  "$UMBRIEL" msg workspace-switch --index "$n" > /dev/null
  "$UMBRIEL" settle
  case $n in 1) color=0xFFFF0000;; 2) color=0xFF00FF00;; 3) color=0xFF0000FF;; esac
  FILL_COLOR=$color "$UMBRIEL_UNMAP_CLIENT" "gesture-$n" 1280 720 > "$UMBRIEL_RUNTIME_DIR/$n.log" 2>&1 &
  await_lines "$UMBRIEL_RUNTIME_DIR/$n.log" mapped 1
  "$UMBRIEL" msg window-toggle-fullscreen > /dev/null
  "$UMBRIEL" settle
done
"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
"$UMBRIEL" settle
"$UMBRIEL_POINTER_CLIENT" 1280 720 move 640 360
"$UMBRIEL" clock-freeze
swipe() { "$UMBRIEL" swipe-test "$@" --json; }
frame() {
  "$UMBRIEL" clock-advance 1
  grim "$IMAGE"
  local top bottom
  top=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" pixel 640 180)
  bottom=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" pixel 640 540)
  [[ $top == "$1" && $bottom == "$2" ]] || { echo "gesture pixels: top=$top bottom=$bottom, expected $1 / $2"; return 1; }
}
active() { "$UMBRIEL" windows --json | jq -r '.[] | select(.active) | .title'; }
swipe begin 1000 > /dev/null
frame '0 255 0' '0 255 0'
swipe update 1100 0 -150 | jq -e '.reveal and (.progress == 0.5)' > /dev/null
frame '0 0 255' '0 255 0'
[[ $(active) == gesture-2 ]]
# Cross the base exactly, then select the participant on the opposite side.
swipe update 1200 0 150 | jq -e '.progress == 0' > /dev/null
frame '0 255 0' '0 255 0'
swipe update 1300 0 150 | jq -e '.reveal and (.progress == -0.5)' > /dev/null
frame '0 255 0' '255 0 0'
swipe end 1800 1 > /dev/null
"$UMBRIEL" clock-advance 1000
frame '0 255 0' '0 255 0'
[[ $(active) == gesture-2 ]]
# Release over the threshold follows native target selection and settling.
swipe begin 2000 > /dev/null
swipe update 2100 0 -240 > /dev/null
swipe end 2600 0 > /dev/null
[[ $(active) == gesture-3 ]]
"$UMBRIEL" clock-advance 1000
frame '0 0 255' '0 0 255'
# Spring settling after direct control uses the same live reveal binding.
sed -i 's/^curve = "linear"$/curve = "spring:1,120"/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
swipe begin 3000 > /dev/null
swipe update 3100 0 240 | jq -e '.reveal and (.progress == -0.8)' > /dev/null
swipe end 3600 0 > /dev/null
[[ $(active) == gesture-2 ]]
"$UMBRIEL" clock-advance 5000
frame '0 255 0' '0 255 0'
# Freeze the mid-swipe frame before returning the underlying workspace to its resting position.
swipe begin 4000 > /dev/null
swipe update 4100 0 -150 | jq -e '.progress == 0.5' > /dev/null
frame '0 0 255' '0 255 0'
readonly CROP="$UMBRIEL_RUNTIME_DIR/swipe.png"
"$UMBRIEL" msg screenshot-region --pipe "cat > '$CROP.part' && mv '$CROP.part' '$CROP'" > /dev/null
"$UMBRIEL" clock-advance 5000
"$UMBRIEL_POINTER_CLIENT" 1280 720 move 600 100 press 272 move 680 620 release 272 tap 28
swipe update 4200 0 -140 > /dev/null
swipe end 4300 0 > /dev/null
for _ in $(seq 100); do
  [[ -f $CROP ]] && break
  sleep 0.02
done
[[ $("$UMBRIEL_PIXEL_PROBE" "$CROP" pixel 40 80) == '0 0 255' ]]
[[ $("$UMBRIEL_PIXEL_PROBE" "$CROP" pixel 40 440) == '0 255 0' ]]
[[ $(active) == gesture-2 ]]
frame '0 255 0' '0 255 0'
"$UMBRIEL" clock-resume
"$UMBRIEL" settle
echo 'direct swipe progress, zero crossing, reversed participant, cancellation, release and spring settling verified'
