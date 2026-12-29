#!/usr/bin/env bash
# harness: outputs=2
# One release covers the whole native-resolution batch. The picked display and sampled color
# come from the rotated output even when the first output has a different scale.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'EOF'
[output.HEADLESS-1]
mode = "800x600"
position = [0, 0]
[output.HEADLESS-2]
mode = "640x480"
transform = "90"
scale = 1.25
position = [800, 0]
EOF
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle > /dev/null
readonly MARKER="$UMBRIEL_RUNTIME_DIR/marker.log"
readonly LOG="$UMBRIEL_RUNTIME_DIR/screenshot.log"
"$UMBRIEL_LAYER_CLIENT" HEADLESS-2 0 overlay-layer > "$MARKER" 2>&1 &
await_lines "$MARKER" ready 1
"$UMBRIEL" settle > /dev/null
# The batch can finish during a press. The display picker waits for a new click.
pointer_hold 1184 600 move 40 20 press 272 -- release 272
"$UMBRIEL_SCREENSHOT_CLIENT" > "$LOG" &
client=$!
await_lines "$LOG" 'request 3' 1
pointer_release
"$UMBRIEL_POINTER_CLIENT" 1184 600 move 830 40 press 272 release 272
await_lines "$LOG" 'request 4' 1
"$UMBRIEL_POINTER_CLIENT" 1184 600 move 0 0 move 799 599 move 830 40 notch -1 tap 106
"$UMBRIEL" cursor-state --json | jq -e '.image == null' > /dev/null
"$UMBRIEL_POINTER_CLIENT" 1184 600 tap 28
await_lines "$LOG" 'request 5' 1
"$UMBRIEL_POINTER_CLIENT" 1184 600 tap 1
await_lines "$LOG" 'request 6' 1
"$UMBRIEL_POINTER_CLIENT" 1184 600 move 700 100 press 272 move 900 180 release 272
await_lines "$LOG" 'request 11' 1
"$UMBRIEL_POINTER_CLIENT" 1184 600 move 40 20 press 272 move 200 150 release 272 mod ctrl tap 46 mod none
await_lines "$LOG" 'request 12' 1
"$UMBRIEL_POINTER_CLIENT" 1184 600 move 40 20 press 272 move 200 150 release 272 mod ctrl tap 31 mod none
await_lines "$LOG" 'request 17' 1
# Replace a restored box from inside. Space moves it from outside, then resizes the bottom right corner.
# An unrelated button release must not end a resize. Releasing Space ends it before the next motion.
"$UMBRIEL_POINTER_CLIENT" 1184 600 \
  move 150 140 press 272 move 350 300 release 272 \
  key-press 57 move 50 50 press 272 move 80 70 release 272 \
  move 280 240 press 273 move 285 245 release 273 \
  move 350 300 press 273 click 272 move 390 330 key-release 57 move 410 350 release 273 tap 28
wait "$client"
for serial in 13 14 15 16; do
  grep -qx "failed $serial" "$LOG"
done
grep -qx 'region 17 180 160 240x190' "$LOG"
grep -qx 'frame 17  240x190' "$LOG"
grep -qx 'ready 17 0' "$LOG"
grep -qx 'ready 11 1' "$LOG"
grep -qx 'ready 12 2' "$LOG"
cat "$LOG"
grep -qx 'frame 1 HEADLESS-1 800x600' "$LOG"
grep -qx 'frame 1 HEADLESS-2 480x640' "$LOG"
grep -qx 'ready 1 0' "$LOG"
grep -qx 'failed 2' "$LOG"
grep -qx 'frame 3  480x640' "$LOG"
grep -qx 'ready 3 0' "$LOG"
grep -qx 'color 4 ff0000' "$LOG"
grep -qx 'cancelled 5' "$LOG"
grep -qx 'region 6 700 100 200x80' "$LOG"
grep -qx 'frame 6  250x100' "$LOG"
grep -qx 'ready 6 0' "$LOG"
grep -qx 'failed 7' "$LOG"
grep -qx 'failed 8' "$LOG"
grep -qx 'frame 9  800x600' "$LOG"
grep -qx 'ready 9 0' "$LOG"
grep -qx 'frame 10  1480x750' "$LOG"
grep -qx 'ready 10 0' "$LOG"
# The protocol client left a color picker open when it destroyed its manager.
"$UMBRIEL" msg screenshot-region --pipe "cat > /dev/null" > /dev/null
"$UMBRIEL_POINTER_CLIENT" 1184 600 tap 1
