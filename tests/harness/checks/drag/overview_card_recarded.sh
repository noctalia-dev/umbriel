#!/usr/bin/env bash
# A window keeps living while its overview card is held. Floating it gives it a new card, which ends the drag and leaves
# a middle press working. Moving it to an output that appeared after the overview opened, which shows no cards, takes the
# card away: that ends a drag too, while a pan that began on the card goes on and closes nothing.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly BTN_LEFT=272
readonly BTN_MIDDLE=274

cat >> "$UMBRIEL_CONFIG" <<'EOF2'

[output.HEADLESS-1]
position = [0, 0]
workspaces = 2

[output.HEADLESS-2]
position = [1280, 0]

[animation]
enabled = false

[overview]
zoom = 0.5

[layout.scrolling]
default_extent_fraction = 0.5
center_focused = "never"
EOF2
"$UMBRIEL" msg config-reload > /dev/null

foot --title=held sh -c 'sleep 120' > /dev/null 2>&1 &
await_window held
"$UMBRIEL" settle

held() { "$UMBRIEL" windows --json | jq -r --arg field "$1" '.[] | select(.title == "held") | .[$field]'; }

expect_held() {
  if [[ $(held "$1") != "$2" ]]; then
    echo "$3: expected $1 $2: $("$UMBRIEL" windows --json)"
    exit 1
  fi
}

active_row() {
  "$UMBRIEL" workspaces --json | jq -r '.[] | select(.output == "HEADLESS-1" and .active) | .index'
}

# The 1280x720 output previews at half size from 320,180.
card_x=$((320 + ($(held x) + $(held w) / 2) / 2))
card_y=$((180 + ($(held y) + $(held h) / 2) / 2))
# Absolute pointer positions span the layout, which is twice as wide once the second output is there.
wide_x=$((card_x / 2))

"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle
pointer_hold 1280 720 move "$card_x" "$card_y" press "$BTN_LEFT" move $((card_x + 40)) "$card_y" \
  -- move $((card_x + 80)) "$card_y" release "$BTN_LEFT"
"$UMBRIEL" msg window-toggle-floating > /dev/null
pointer_release
"$UMBRIEL" settle
expect_held floating true "floating the window under a drag"
"$UMBRIEL" msg window-toggle-floating > /dev/null
"$UMBRIEL" settle

# Leaves the overview showing the first output alone.
move_out_of_overview() {
  "$UMBRIEL" output-create HEADLESS-2 > /dev/null
  "$UMBRIEL" msg window-move-to-workspace-silent --index 1 --output HEADLESS-2 > /dev/null
  expect_held output HEADLESS-2 "moving the window to the new output"
}
bring_back() {
  "$UMBRIEL" msg overview-close > /dev/null
  "$UMBRIEL" settle
  "$UMBRIEL" output-destroy HEADLESS-2 > /dev/null
  "$UMBRIEL" msg workspace-switch --index 1 --output HEADLESS-1 > /dev/null
  "$UMBRIEL" msg window-focus "$(held id)" > /dev/null
  "$UMBRIEL" msg window-move-to-workspace --index 1 --output HEADLESS-1 > /dev/null
  "$UMBRIEL" settle
  "$UMBRIEL" msg overview-open > /dev/null
  "$UMBRIEL" settle
}

# The window left the drag, so the release lands nothing.
pointer_hold 1280 720 move "$card_x" "$card_y" press "$BTN_LEFT" move $((card_x + 40)) "$card_y" \
  -- move $((wide_x + 40)) "$card_y" release "$BTN_LEFT"
move_out_of_overview
pointer_release
"$UMBRIEL" settle
expect_held output HEADLESS-2 "releasing after the window left the overview"
bring_back

pointer_hold 1280 720 move "$card_x" "$card_y" press "$BTN_MIDDLE" \
  -- move "$wide_x" $((card_y - 20)) move "$wide_x" $((card_y - 140)) release "$BTN_MIDDLE"
move_out_of_overview
pointer_release
"$UMBRIEL" settle
expect_held title held "panning on after the window left the overview"
if [[ $(active_row) != 2 ]]; then
  echo "the pan stopped with the window it began on: workspace $(active_row) is active"
  exit 1
fi
bring_back

pointer_hold 1280 720 move "$card_x" "$card_y" press "$BTN_MIDDLE" -- release "$BTN_MIDDLE"
"$UMBRIEL" msg window-toggle-floating > /dev/null
pointer_release
for _ in $(seq 100); do
  [[ -z $(held title) ]] && exit 0
  sleep 0.05
done
echo "a middle click on a card replaced under it did not close the window"
exit 1
