#!/usr/bin/env bash
# A parked Mod+drag keeps a client wider than its tile cropped to the slot. An
# oversized surface is the mechanism behind the Xwayland report: a client that
# keeps its own size is cropped by the resting presentation, and drag start must
# not expose the rest of the buffer.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly BTN_LEFT=272
readonly OUTPUT_W=1280
readonly OUTPUT_H=720
readonly IMAGE="$UMBRIEL_RUNTIME_DIR/parked-oversized.png"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[input]
client_window_drag = false
[layout]
mode = "dwindle"
gap = 0
drag_move_swap = true
[animation]
enabled = false
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
drag_opacity = 1.0
title_bar.mode = "off"
[appearance.shadow]
enabled = false
[colors]
backdrop = "#00FF00FF"
insert_hint = "#FF0000FF"
EOF
"$UMBRIEL" msg config-reload > /dev/null

# This client keeps its own 900x600 buffer instead of following configures.
FILL_COLOR=0xFF0000FF "$UMBRIEL_UNMAP_CLIENT" big-a 900 600 > "$UMBRIEL_RUNTIME_DIR/big-a.log" 2>&1 &
pid=$!
trap 'kill "$pid" 2>/dev/null || true' EXIT
await_lines "$UMBRIEL_RUNTIME_DIR/big-a.log" mapped 1
foot --config=/dev/null --override=colors-dark.background=00FF00 --override=colors-dark.foreground=00FF00 \
  --title=way-right sh -c 'sleep 120' > /dev/null 2>&1 &
await_window way-right
"$UMBRIEL" settle

box() { window_by_title "$1" | jq -r '"\(.x) \(.y) \(.w) \(.h)"'; }
painted() {
  grim "$IMAGE"
  "$UMBRIEL_PIXEL_PROBE" "$IMAGE" bbox 'b > 0.9 && r < 0.2 && g < 0.2'
}

read -r bx by bw bh < <(box big-a)
read -r fx fy fw fh < <(box way-right)
slot_width=$((fx - bx))
before=$(painted)
read -r before_x before_y before_w before_h <<< "$before"
if ((before_w > slot_width)); then
  echo "the oversized client was not cropped at rest: $before in a ${slot_width}px slot"
  exit 1
fi

pointer_hold "$OUTPUT_W" "$OUTPUT_H" move $((bx + bw / 2)) $((by + bh / 2)) mod logo press "$BTN_LEFT" -- \
  move $((fx + fw / 2)) $((fy + fh / 2)) mark mid hold
pointer_step mid
"$UMBRIEL" settle
during=$(painted)
read -r during_x during_y during_w during_h <<< "$during"
if ((during_x != before_x || during_y != before_y || during_w != before_w || during_h != before_h)); then
  echo "the parked drag exposed the client's full buffer: $before became $during"
  exit 1
fi
hint=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" bbox 'r > 0.9 && g < 0.2 && b < 0.2')
if [[ ${hint:-0 0 0 0} == "0 0 0 0" ]]; then
  echo "the parked drag drew no hint"
  exit 1
fi

pointer_release
"$UMBRIEL" settle
echo "a parked drag kept an oversized client cropped to its slot"
