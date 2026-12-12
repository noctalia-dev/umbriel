#!/usr/bin/env bash
# A window rule's block_move keeps pointer drags from moving the window:
# Mod+left drags are ignored while the rule is on, and the same drag moves the
# window again once block_move is turned off with a config reload.
set -euo pipefail

readonly BTN_LEFT=272 # evdev BTN_LEFT
readonly OUTPUT_W=1280
readonly OUTPUT_H=720
readonly POINTER="${UMBRIEL_POINTER_CLIENT:-./build-debug/tests/pointer-client}"

if [[ ! -x $POINTER ]]; then
  echo "input helpers are not available"
  exit 1
fi

window_box() {
  "$UMBRIEL" windows --json | jq -r '.[0] | "\(.x) \(.y) \(.w) \(.h)"'
}

drag_window_center() {
  local x y
  read -r x y < <("$UMBRIEL" windows --json | jq -r '.[0] | "\(.x + .w / 2 | floor) \(.y + .h / 2 | floor)"')
  "$POINTER" "$OUTPUT_W" "$OUTPUT_H" \
    move "$x" "$y" mod logo press "$BTN_LEFT" \
    move $((x + 40)) "$((y + 40))" move $((x + 80)) "$((y + 80))" \
    release "$BTN_LEFT" mod none
  "$UMBRIEL" settle
}

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[[window_rule]]
match.app_id = "^foot$"
default_floating = true
block_move = true
EOF
"$UMBRIEL" msg config-reload > /dev/null

foot sh -c 'sleep 120' > /dev/null 2>&1 &
for _ in $(seq 60); do
  [[ $("$UMBRIEL" windows --json | jq 'length') -eq 1 ]] && break
  sleep 0.25
done
"$UMBRIEL" settle

failed=0

before=$(window_box)
drag_window_center
after=$(window_box)
if [[ $after != "$before" ]]; then
  echo "Mod+left drag moved a block_move window: $before to $after"
  failed=1
fi

sed -i "s/^block_move = true$/block_move = false/" "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null

before=$(window_box)
drag_window_center
after=$(window_box)
if [[ $after == "$before" ]]; then
  echo "Mod+left drag did not move the window after block_move = false: $after"
  failed=1
fi

if ((failed != 0)); then
  exit 1
fi