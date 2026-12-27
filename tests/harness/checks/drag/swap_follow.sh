#!/usr/bin/env bash
# Live drags are the guard for the opt-in swap move: the default drag follows
# the pointer, and enabling the setting must not change a title-bar drag.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly BTN_LEFT=272
readonly OUTPUT_W=1280
readonly OUTPUT_H=720
readonly IMAGE="$UMBRIEL_RUNTIME_DIR/dwindle-live-move.png"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[layout]
mode = "dwindle"
gap = 0
[animation]
enabled = false
[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0
drag_opacity = 0.0
[appearance.shadow]
enabled = false
[colors]
backdrop = "#00FF00FF"
insert_hint = "#FF0000FF"
EOF
"$UMBRIEL" msg config-reload > /dev/null

for name in a b; do
  foot --config=/dev/null --override=colors-dark.background=000000 \
    --title="live-$name" sh -c 'sleep 120' > /dev/null 2>&1 &
done
for _ in $(seq 60); do
  [[ $("$UMBRIEL" windows --json | jq 'length') -eq 2 ]] && break
  sleep 0.25
done
if [[ $("$UMBRIEL" windows --json | jq 'length') -ne 2 ]]; then
  echo "timed out waiting for two dwindle clients"
  exit 1
fi
"$UMBRIEL" settle

box() {
  window_by_title "$1" | jq -r '"\(.x) \(.y) \(.w) \(.h)"'
}

read -r ax ay aw ah < <(box live-a)
read -r bx by bw bh < <(box live-b)
source_x=$((ax + aw / 2))
source_y=$((ay + ah / 2))
target_x=$((bx + bw / 2))
target_y=$((by + bh / 2))

pointer_hold "$OUTPUT_W" "$OUTPUT_H" move "$source_x" "$source_y" mod logo press "$BTN_LEFT" \
  move "$target_x" "$target_y" -- release "$BTN_LEFT" mod none
"$UMBRIEL" settle

read -r held_bx held_by held_bw held_bh < <(box live-b)
if ((held_bw <= bw)); then
  echo "the default follow mode parked the dragged tile: live-b stayed ${held_bw}x${held_bh} instead of filling the freed space"
  exit 1
fi

grim "$IMAGE"
# The original hint covers the half of the target under the pointer. Probe the
# outer part of that half, which the centre swap hint would leave clear.
if ((target_x < held_bx + held_bw / 2)); then
  pointer_left=1
  hint_x=$((held_bx + held_bw * 5 / 100))
else
  pointer_left=0
  hint_x=$((held_bx + held_bw * 80 / 100))
fi
hint_y=$((held_by + held_bh * 20 / 100))
hint_w=$((held_bw * 15 / 100))
hint_h=$((held_bh * 60 / 100))
region="${hint_w}x${hint_h}+${hint_x}+${hint_y}"
red=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" count 'r > 0.9 && g < 0.2 && b < 0.2' "$region")
if ((red < hint_w * hint_h * 9 / 10)); then
  echo "follow mode did not draw the original half-split hint: $red red pixels in $region"
  exit 1
fi

pointer_release
"$UMBRIEL" settle

if [[ $("$UMBRIEL" windows --json | jq 'length') -ne 2 ]]; then
  echo "the drop lost a window"
  exit 1
fi
read -r final_ax _ _ _ < <(box live-a)
read -r final_bx _ _ _ < <(box live-b)
if ((pointer_left && final_ax >= final_bx)) || ((!pointer_left && final_ax <= final_bx)); then
  echo "the drop did not insert the dragged tile on the pointer's side: live-a x=$final_ax, live-b x=$final_bx"
  exit 1
fi

# The setting only changes Mod+drag. A title-bar drag still follows the
# pointer and splits at the pointer, leaving swap targeting to the parked move.
cat >> "$UMBRIEL_CONFIG" <<'EOF'

[appearance.title_bar]
mode = "forced"
EOF
"$UMBRIEL" config set layout.drag_move_swap true > /dev/null
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" settle

read -r ax ay aw ah < <(box live-a)
pointer_hold "$OUTPUT_W" "$OUTPUT_H" \
  move $((ax + aw / 2)) $((ay - 14)) press "$BTN_LEFT" -- \
  move $((OUTPUT_W / 2)) $((OUTPUT_H / 2)) mark bar hold
pointer_step bar
"$UMBRIEL" settle
# The freed tile now fills the output. Probe the outer part of its pointer
# half: the live half-split hint covers it, a swap centre rectangle does not.
read -r bx by bw bh < <(box live-b)
hint_x=$((bx + bw * 5 / 100))
hint_y=$((by + bh * 20 / 100))
hint_w=$((bw * 15 / 100))
hint_h=$((bh * 60 / 100))
region="${hint_w}x${hint_h}+${hint_x}+${hint_y}"
grim "$IMAGE"
red=$("$UMBRIEL_PIXEL_PROBE" "$IMAGE" count 'r > 0.9 && g < 0.2 && b < 0.2' "$region")
if ((red < hint_w * hint_h * 9 / 10)); then
  echo "the title-bar drag did not draw the live half-split hint: $red red pixels in $region"
  exit 1
fi
pointer_release
"$UMBRIEL" settle
if [[ $("$UMBRIEL" windows --json | jq 'length') -ne 2 ]]; then
  echo "the title-bar drop lost or gained a window"
  exit 1
fi

echo "live drags stayed live: the default and a title-bar drag followed the pointer and split"
