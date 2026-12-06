#!/usr/bin/env bash
# harness: outputs=2
# A scrolling column parked past its output's edge is not on show, and its layout box lies over the neighbouring
# output. Opening the window spread must not draw its card there: the card appears only on the output it lands on.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly RIGHT_SHOT="$UMBRIEL_RUNTIME_DIR/spread-right.png"
readonly LEFT_SHOT="$UMBRIEL_RUNTIME_DIR/spread-left.png"

output_x() {
  "$UMBRIEL" outputs | awk -v name="$1" '$1 == name {found = 1; next} found && /Position:/ {split($2, p, ","); print p[1]; exit}'
}

green_count() {
  "$UMBRIEL_PIXEL_PROBE" "$1" count 'g > 0.7 && r < 0.2 && b < 0.2'
}

first_x=$(output_x HEADLESS-1)
second_x=$(output_x HEADLESS-2)
if [[ -z $first_x || -z $second_x || $first_x == "$second_x" ]]; then
  echo "expected two outputs side by side, got x=$first_x and x=$second_x"
  exit 1
fi
if ((first_x < second_x)); then
  left=HEADLESS-1 right=HEADLESS-2 left_x=$first_x
else
  left=HEADLESS-2 right=HEADLESS-1 left_x=$second_x
fi

cat >> "$UMBRIEL_CONFIG" <<EOF

[layout.scrolling]
default_extent_fraction = 1.0

[animation.overview]
curve = "linear"
duration_ms = 1000

[appearance.blur]
enabled = false

[colors.overview]
background_tint = "#000000FF"

[overview]
titles = false

[[window_rule]]
match.app_id = "^spread-red$"
default_output = "$left"

[[window_rule]]
match.app_id = "^spread-green$"
default_output = "$left"
EOF
"$UMBRIEL" msg config-reload > /dev/null

wait_for_windows() {
  for _ in $(seq 60); do
    [[ $("$UMBRIEL" windows --json | jq 'length') -eq $1 ]] && return
    sleep 0.1
  done
  echo "setup: expected $1 windows"
  exit 1
}

# One after the other, so the green window is the second column.
APP_ID=spread-red FILL_COLOR=0xFFFF0000 "$CLIENT" spread-red 900 500 > "$UMBRIEL_RUNTIME_DIR/red.log" 2>&1 &
wait_for_windows 1
APP_ID=spread-green FILL_COLOR=0xFF00FF00 "$CLIENT" spread-green 900 500 > "$UMBRIEL_RUNTIME_DIR/green.log" 2>&1 &
wait_for_windows 2

# Full-width columns: focusing the first scrolls the strip so the second sits past the left output's right edge.
"$UMBRIEL" msg column-focus-first > /dev/null
"$UMBRIEL" settle
grim -o "$left" "$LEFT_SHOT"
IFS=x read -r left_width _ < <("$UMBRIEL_PIXEL_PROBE" "$LEFT_SHOT" size)
green_x=$("$UMBRIEL" windows --json | jq -r '.[] | select(.app_id == "spread-green") | .x')
if ((green_x < left_x + left_width)); then
  echo "setup: spread-green at x=$green_x is still on $left (x $left_x, width $left_width)"
  exit 1
fi

# The spread gathers onto the output under the pointer.
"$UMBRIEL_POINTER_CLIENT" 1280 720 output "$left" move 640 360
"$UMBRIEL" settle

# A tenth into a linear 1000 ms opening, the green card is still close to its off-screen origin over the right output.
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg overview-toggle spread > /dev/null
"$UMBRIEL" clock-advance 100
grim -o "$right" "$RIGHT_SHOT"
leaked=$(green_count "$RIGHT_SHOT")
if ((leaked > 0)); then
  echo "the spread drew $leaked pixels of a $left card on $right while opening"
  exit 1
fi

"$UMBRIEL" clock-advance 2000
grim -o "$left" "$LEFT_SHOT"
landed=$(green_count "$LEFT_SHOT")
if ((landed < 1000)); then
  echo "the green card did not land on $left: $landed green pixels"
  exit 1
fi

echo "a column parked past $left's edge stays off $right while the spread opens ($landed px landed on $left)"
