#!/usr/bin/env bash
# A drag cancelled before it drops anywhere puts the window back with every row of its column at its old height, both
# when opening the overview cancels a Mod+drag and when closing the overview cancels a card drag. A drop elsewhere
# leaves those heights behind.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly BTN_LEFT=272

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[layout.scrolling]
default_extent_fraction = 0.4

[overview]
zoom = 0.5

[animation]
duration_ms = 1
curve = "linear"
EOF
"$UMBRIEL" msg config-reload > /dev/null

for title in top bottom; do
  foot --title="$title" sh -c 'sleep 120' > /dev/null 2>&1 &
  await_window "$title"
done
"$UMBRIEL" msg window-consume-left > /dev/null
"$UMBRIEL" msg window-modify-height-up 0.3 > /dev/null
"$UMBRIEL" settle

column_state() { "$UMBRIEL" windows --json | jq -c 'sort_by(.title) | map({title, column, y, h})'; }
before=$(column_state)

expect_unchanged() {
  local after
  after=$(column_state)
  [[ $after == "$before" ]] || { echo "$1 changed the column from $before to $after"; exit 1; }
}

expect_lifted() {
  "$UMBRIEL" settle
  [[ $(window_by_title "$1" | jq '.column') == -1 ]] || { echo "the drag did not lift '$1'"; exit 1; }
}

read -r x y <<< "$(window_by_title bottom | jq -r '"\(.x + 300) \(.y + 60)"')"
pointer_hold 1280 720 mod logo move "$x" "$y" press "$BTN_LEFT" move "$((x + 40))" "$((y + 40))" -- release "$BTN_LEFT" mod none
expect_lifted bottom
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle
"$UMBRIEL" msg overview-close > /dev/null
pointer_release
"$UMBRIEL" settle
expect_unchanged "a Mod+drag cancelled by the overview"

# Overview cards at zoom 0.5 on a 1280x720 output: world (x, y) shows at (320 + x/2, 180 + y/2).
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" settle
read -r x y <<< "$(window_by_title bottom | jq -r '"\(320 + (.x + .w / 2) / 2 | floor) \(180 + (.y + .h / 2) / 2 | floor)"')"
pointer_hold 1280 720 move "$x" "$y" press "$BTN_LEFT" move "$((x + 30))" "$((y + 30))" -- release "$BTN_LEFT"
expect_lifted bottom
"$UMBRIEL" msg overview-close > /dev/null
pointer_release
"$UMBRIEL" settle
expect_unchanged "an overview drag cancelled by closing the overview"

foot --title=lone sh -c 'sleep 120' > /dev/null 2>&1 &
await_window lone
"$UMBRIEL" msg window-modify-secondary-extent -0.3 > /dev/null
"$UMBRIEL" settle
shortened=$(window_by_title lone | jq '.h')
read -r x y <<< "$(window_by_title lone | jq -r '"\(.x + 300) \(.y + 60)"')"
left=$(window_by_title top | jq '.x + 20')
pointer_hold 1280 720 mod logo move "$x" "$y" press "$BTN_LEFT" move "$((x - 40))" "$y" move "$left" 360 -- release "$BTN_LEFT" mod none
expect_lifted lone
pointer_release
"$UMBRIEL" settle
if ! window_by_title lone | jq -e --argjson shortened "$shortened" '.column == 0 and .h > $shortened' > /dev/null; then
  echo "a lone column dropped elsewhere kept the height it had: $(window_by_title lone)"
  exit 1
fi

echo "cancelled drags put the column back as it was, and a drop elsewhere does not"
