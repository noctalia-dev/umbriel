#!/usr/bin/env bash
# A window rule's block_move keeps a pointer drag in the workspace overview or the spread from moving the window: the
# card's drag never starts, and the same drags move the window again once block_move is turned off with a config reload.
set -euo pipefail
source "$(dirname "$UMBRIEL_HARNESS_LIB")/title_bar.sh"

readonly BTN_LEFT=272 # evdev BTN_LEFT
readonly SUBJECT="block-move-overview"

title_bar_config
cat >> "$UMBRIEL_CONFIG" <<'CONFIG'
[output.HEADLESS-1]
workspaces = 3
[overview]
zoom = 0.5
[[window_rule]]
match.title = "^block-move-overview$"
default_floating = true
default_floating_size_px = { width = 480, height = 300 }
default_position = { x = 100, y = 100, anchor = "top_left" }
block_move = true
CONFIG
"$UMBRIEL" msg config-reload > /dev/null

"$UMBRIEL_UNMAP_CLIENT" "$SUBJECT" 480 300 > "$UMBRIEL_RUNTIME_DIR/$SUBJECT.log" 2>&1 &
await_window "$SUBJECT"
title_bar_wait_field "$SUBJECT" floating true
"$UMBRIEL" settle > /dev/null

# Each 1280x720 output has a 640x360 preview centered at +320+180, so a window maps to half of its offset.
card_center() {
  title_bar_window "$SUBJECT" | jq -r '"\((320 + (.x + .w / 2) / 2) | floor) \((180 + (.y + .h / 2) / 2) | floor)"'
}

drag_card() {
  local x y
  read -r x y < <(card_center)
  "$UMBRIEL" msg overview-open > /dev/null
  "$UMBRIEL" settle > /dev/null
  "$UMBRIEL_POINTER_CLIENT" 1280 720 move "$x" "$y" press "$BTN_LEFT" \
    move "$((x + 120))" "$((y + 80))" pause 100 release "$BTN_LEFT"
  "$UMBRIEL" settle > /dev/null
}

# Drops the spread's only card on the second tile of the workspace strip (geometry as in overview/spread_workspace_strip).
drag_spread_card() {
  "$UMBRIEL" msg overview-open spread > /dev/null
  "$UMBRIEL" settle > /dev/null
  "$UMBRIEL_POINTER_CLIENT" 1280 720 move 736 360 press "$BTN_LEFT" move 716 360 move 96 349 release "$BTN_LEFT"
  "$UMBRIEL" msg overview-close > /dev/null
  "$UMBRIEL" settle > /dev/null
}

before=$(title_bar_window "$SUBJECT" | jq -r '"\(.x) \(.y) \(.w) \(.h) \(.column)"')
drag_card
after=$(title_bar_window "$SUBJECT" | jq -r '"\(.x) \(.y) \(.w) \(.h) \(.column)"')
if [[ $after != "$before" ]]; then
  echo "an overview card drag moved a block_move window: $before to $after"
  exit 1
fi

workspace=$(title_bar_window "$SUBJECT" | jq -r .workspace)
drag_spread_card
if [[ $(title_bar_window "$SUBJECT" | jq -r .workspace) != "$workspace" ]]; then
  echo "a spread card drag moved a block_move window to another workspace: $(title_bar_window "$SUBJECT")"
  exit 1
fi

sed -i "s/^block_move = true$/block_move = false/" "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null

before=$(title_bar_window "$SUBJECT" | jq -r '"\(.x) \(.y)"')
drag_card
after=$(title_bar_window "$SUBJECT" | jq -r '"\(.x) \(.y)"')
if [[ $after == "$before" ]]; then
  echo "an overview card drag did not move the window after block_move = false: $after"
  exit 1
fi

drag_spread_card
if [[ $(title_bar_window "$SUBJECT" | jq -r .workspace) == "$workspace" ]]; then
  echo "a spread card drag did not move the window after block_move = false: $(title_bar_window "$SUBJECT")"
  exit 1
fi

echo "block_move windows keep their place in overview and spread card drags and move again once the rule is off"
