#!/usr/bin/env bash
# A window rule's block_move keeps pointer drags from moving the window:
# Mod+left drags are ignored while the rule is on, and the refused press still
# reaches the client as an ordinary click with its release paired. The same
# drag moves the window again once block_move is turned off with a config
# reload.
set -euo pipefail

readonly BTN_LEFT=272 # evdev BTN_LEFT
readonly OUTPUT_W=1280
readonly OUTPUT_H=720
readonly SUBJECT="block-move-subject"
readonly POINTER="${UMBRIEL_POINTER_CLIENT:-./build-debug/tests/pointer-client}"
readonly SUBJECT_CLIENT="${UMBRIEL_SEAT_LOG_CLIENT:-./build-debug/tests/seat-log-client}"
readonly LOG="$UMBRIEL_RUNTIME_DIR/block-move-subject.log"

if [[ ! -x $POINTER || ! -x $SUBJECT_CLIENT ]]; then
  echo "input helpers are not available"
  exit 1
fi

subject_box() {
  "$UMBRIEL" windows --json | jq -r --arg t "$SUBJECT" '.[] | select(.title == $t) | "\(.x) \(.y) \(.w) \(.h)"'
}

count_button_state() {
  grep -c "^pointer-button code=$BTN_LEFT state=$1$" "$LOG" || true
}

drag_subject_center() {
  local x y
  read -r x y < <(subject_box | awk '{print int($1 + $3 / 2), int($2 + $4 / 2)}')
  "$POINTER" "$OUTPUT_W" "$OUTPUT_H" \
    move "$x" "$y" mod logo press "$BTN_LEFT" \
    move $((x + 40)) "$((y + 40))" move $((x + 80)) "$((y + 80))" \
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

"$SUBJECT_CLIENT" "$SUBJECT" > "$LOG" 2>&1 &
for _ in $(seq 60); do
  [[ -n $(subject_box) ]] && break
  sleep 0.25
done
"$UMBRIEL" settle

failed=0

before=$(subject_box)
drag_subject_center
after=$(subject_box)
if [[ $after != "$before" ]]; then
  echo "Mod+left drag moved a block_move window: $before to $after"
  failed=1
fi
pressed=$(count_button_state pressed)
released=$(count_button_state released)
if [[ $pressed != 1 || $released != 1 ]]; then
  echo "Mod+left press and release did not reach the client as a pair: pressed=$pressed released=$released"
  failed=1
fi

sed -i "s/^block_move = true$/block_move = false/" "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null

before=$(subject_box)
drag_subject_center
after=$(subject_box)
if [[ $after == "$before" ]]; then
  echo "Mod+left drag did not move the window after block_move = false: $after"
  failed=1
fi

if ((failed != 0)); then
  exit 1
fi