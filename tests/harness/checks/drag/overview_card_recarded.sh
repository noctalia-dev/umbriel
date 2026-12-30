#!/usr/bin/env bash
# A window keeps living while its overview card is held: floating it gives it a new card, and sending it to a scratchpad
# takes the card away. Either ends the drag where the window is, and a middle press survives the new card.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly BTN_LEFT=272
readonly BTN_MIDDLE=274

cat >> "$UMBRIEL_CONFIG" <<'EOF2'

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

# The 1280x720 output previews at half size from 320,180.
card_x=$((320 + ($(held x) + $(held w) / 2) / 2))
card_y=$((180 + ($(held y) + $(held h) / 2) / 2))

"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle
pointer_hold 1280 720 move "$card_x" "$card_y" press "$BTN_LEFT" move $((card_x + 40)) "$card_y" \
  -- move $((card_x + 80)) "$card_y" release "$BTN_LEFT"
"$UMBRIEL" msg window-toggle-floating > /dev/null
pointer_release
"$UMBRIEL" settle
if [[ $(held floating) != true ]]; then
  echo "the held window did not stay floating: $("$UMBRIEL" windows --json)"
  exit 1
fi
"$UMBRIEL" msg window-toggle-floating > /dev/null
"$UMBRIEL" settle

# The window left the drag, so the release lands nothing.
pointer_hold 1280 720 move "$card_x" "$card_y" press "$BTN_LEFT" move $((card_x + 40)) "$card_y" \
  -- move $((card_x + 80)) "$card_y" release "$BTN_LEFT"
"$UMBRIEL" msg window-move-to-scratchpad > /dev/null
pointer_release
"$UMBRIEL" settle
if [[ -z $(held scratchpad) ]]; then
  echo "the held window did not stay in its scratchpad: $("$UMBRIEL" windows --json)"
  exit 1
fi
"$UMBRIEL" msg window-restore-from-scratchpad > /dev/null
"$UMBRIEL" settle

pointer_hold 1280 720 move "$card_x" "$card_y" press "$BTN_MIDDLE" -- release "$BTN_MIDDLE"
"$UMBRIEL" msg window-toggle-floating > /dev/null
pointer_release
for _ in $(seq 100); do
  [[ -z $(held title) ]] && exit 0
  sleep 0.05
done
echo "a middle click on a card replaced under it did not close the window"
exit 1
