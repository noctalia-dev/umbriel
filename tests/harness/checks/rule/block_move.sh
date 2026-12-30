#!/usr/bin/env bash
# A window rule's block_move keeps pointer drags from moving the window:
# Mod+left drags are ignored while the rule is on, and the refused press still
# reaches the client as an ordinary click with its release paired. The same
# drag moves the window again once block_move is turned off with a config
# reload.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly BTN_LEFT=272 # evdev BTN_LEFT
readonly OUTPUT_W=1280
readonly OUTPUT_H=720
readonly SUBJECT="block-move-subject"
readonly LOG="$UMBRIEL_RUNTIME_DIR/block-move-subject.log"

subject_box() {
  window_by_title "$SUBJECT" | jq -r '"\(.x) \(.y) \(.w) \(.h)"'
}

drag_subject_center() {
  local x y
  read -r x y < <(subject_box | awk '{print int($1 + $3 / 2), int($2 + $4 / 2)}')
  "$UMBRIEL_POINTER_CLIENT" "$OUTPUT_W" "$OUTPUT_H" \
    move "$x" "$y" mod logo press "$BTN_LEFT" \
    move "$((x + 40))" "$((y + 40))" move "$((x + 80))" "$((y + 80))" \
    release "$BTN_LEFT" mod none
  "$UMBRIEL" settle
}

cat >> "$UMBRIEL_CONFIG" <<EOF

[[window_rule]]
match.title = "^$SUBJECT\$"
default_floating = true
block_move = true
EOF
"$UMBRIEL" msg config-reload > /dev/null

"$UMBRIEL_SEAT_LOG_CLIENT" "$SUBJECT" > "$LOG" 2>&1 &
await_window "$SUBJECT"
"$UMBRIEL" settle

before=$(subject_box)
drag_subject_center
after=$(subject_box)
if [[ $after != "$before" ]]; then
  echo "Mod+left drag moved a block_move window: $before to $after"
  exit 1
fi
await_events "$LOG" "pointer-button code=$BTN_LEFT state=released" 1
pressed=$(events "$LOG" "pointer-button code=$BTN_LEFT state=pressed")
if [[ $pressed != 1 ]]; then
  echo "the client saw a Mod+left release without its press: pressed=$pressed"
  exit 1
fi

sed -i "s/^block_move = true$/block_move = false/" "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null

before=$(subject_box)
drag_subject_center
after=$(subject_box)
if [[ $after == "$before" ]]; then
  echo "Mod+left drag did not move the window after block_move = false: $after"
  exit 1
fi
