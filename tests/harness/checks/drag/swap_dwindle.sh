#!/usr/bin/env bash
# A Mod+drag of a dwindle tile is a swap-mode move: the held window stays painted at
# its original place while the drop hint follows the pointer. A side rectangle
# means insert beside the target; the smaller centre rectangle means swap the
# two tiles exactly. Release is the only thing that changes geometry. Pixel
# probes catch a window that merely kept its IPC slot but followed the pointer.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly BTN_LEFT=272
readonly OUTPUT_W=1280
readonly OUTPUT_H=720
readonly SIDE_IMAGE="$UMBRIEL_RUNTIME_DIR/swap-dwindle-side.png"
readonly SWAP_IMAGE="$UMBRIEL_RUNTIME_DIR/swap-dwindle-swap.png"
readonly NOOP_IMAGE="$UMBRIEL_RUNTIME_DIR/swap-dwindle-noop.png"

# Match the relevant parts of the reported setup: dwindle, no title bars, no
# client-owned drag, and focus-follows with hover raising. Colour the backdrop
# and hint so the scene position is unambiguous in screenshots.
cat >> "$UMBRIEL_CONFIG" <<'EOF'

[input]
client_window_drag = false
[input.focus]
follows_mouse = "always"
hover_raises = true
[layout]
mode = "dwindle"
drag_move_swap = true
gap = 0
client_maximize = "edges"
[appearance]
title_bar.mode = "off"
[colors]
backdrop = "#00FF00FF"
insert_hint = "#FF0000FF"
[appearance.shadow]
enabled = false
EOF
"$UMBRIEL" msg config-reload > /dev/null

for name in a b; do
  foot --config=/dev/null --override=colors-dark.background=000000 \
    --title="swap-dwindle-$name" sh -c 'sleep 120' > /dev/null 2>&1 &
done
for _ in $(seq 60); do
  [[ $("$UMBRIEL" windows --json | jq 'length') -eq 2 ]] && break
  sleep 0.25
done
"$UMBRIEL" settle

win() { window_by_title "$1"; }
box() { win "$1" | jq -r '"\(.x) \(.y) \(.w) \(.h)"'; }
fullscreen_of() { win "$1" | jq -r '.fullscreen'; }
current_fullscreen() {
  "$UMBRIEL" tearing --json | jq -r --arg id "$(win "$1" | jq -r '.id')" \
    '.surfaces[] | select(.id == $id) | .fullscreen'
}

read -r ax ay aw ah < <(box swap-dwindle-a)
read -r bx by bw bh < <(box swap-dwindle-b)
# Dwindle appends the dropped tile to the leaf list, so take the first tile as
# the source; that makes the release placement deterministic.
if ((ax <= bx)); then
  src=swap-dwindle-a
  dst=swap-dwindle-b
else
  src=swap-dwindle-b
  dst=swap-dwindle-a
fi

# Make the two leaves unequal, so an exact swap cannot pass by coincidence.
src_id=$("$UMBRIEL" windows --json | jq -r --arg title "$src" '.[] | select(.title == $title) | .id')
"$UMBRIEL" msg window-focus "$src_id" > /dev/null
"$UMBRIEL" msg window-set-primary-extent 0.3 > /dev/null
"$UMBRIEL" settle > /dev/null
read -r sx sy sw sh < <(box "$src")
read -r dx dy dw dh < <(box "$dst")
if ((sw == dw && sh == dh)); then
  echo "expected unequal dwindle tiles, got $src=$sx,$sy ${sw}x${sh} and $dst=$dx,$dy ${dw}x${dh}"
  exit 1
fi

source_x=$((sx + sw / 2))
source_y=$((sy + sh / 2))
mid_x=$(((source_x + dx + dw / 2) / 2))
mid_y=$(((source_y + dy + dh / 2) / 2))
# First aim at the target's right side strip (40% of its width): insert/split.
side_x=$((dx + dw * 4 / 5))
side_y=$((dy + dh / 2))
# Then move into its centre rectangle (43% of each axis): direct swap.
swap_x=$((dx + dw / 2))
swap_y=$((dy + dh / 2))

# Hold at three pointer positions. The source probe must keep the held window's
# black content (dimmed to 0,64,0 by the default drag opacity) at both target
# marks, while the red hint changes from the target's side strip to its centre.
pointer_hold "$OUTPUT_W" "$OUTPUT_H" move "$source_x" "$source_y" mod logo press "$BTN_LEFT" \
  move "$mid_x" "$mid_y" -- \
  move "$side_x" "$side_y" mark side hold \
  move "$swap_x" "$swap_y" mark centre hold \
  release "$BTN_LEFT" mod none

pointer_step side
"$UMBRIEL" settle > /dev/null
grim "$SIDE_IMAGE"
read -r mr mg mb < <("$UMBRIEL_PIXEL_PROBE" "$SIDE_IMAGE" mean "30x30+$((source_x - 15))+$((source_y - 15))")
if ! ((mr < 40 && mg < 100 && mb < 40)); then
  echo "the tile followed the pointer before the drop: source rgb=$mr,$mg,$mb"
  exit 1
fi
side_w=$(((dw * 40 + 50) / 100))
rest_w=$((dw - side_w))
red_side=$("$UMBRIEL_PIXEL_PROBE" "$SIDE_IMAGE" count 'r > 0.3 && g < 0.2 && b < 0.2' \
  "${side_w}x${dh}+$((dx + rest_w))+$dy")
red_other=$("$UMBRIEL_PIXEL_PROBE" "$SIDE_IMAGE" count 'r > 0.3 && g < 0.2 && b < 0.2' \
  "${rest_w}x${dh}+${dx}+${dy}")
if ((red_side < side_w * dh / 10)); then
  echo "the side insert hint was missing: $red_side red pixels in the target's right strip"
  exit 1
fi
if ((red_other > rest_w * dh / 20)); then
  echo "the side insert hint leaked outside the target's right strip: $red_other red pixels"
  exit 1
fi
if [[ $(box "$src") != "$sx $sy $sw $sh" ]]; then
  echo "the held tile left its dwindle slot at the side hint"
  exit 1
fi

pointer_step centre
"$UMBRIEL" settle > /dev/null
grim "$SWAP_IMAGE"
read -r sr sg sb < <("$UMBRIEL_PIXEL_PROBE" "$SWAP_IMAGE" mean "30x30+$((source_x - 15))+$((source_y - 15))")
if ! ((sr < 40 && sg < 100 && sb < 40)); then
  echo "the tile followed the pointer onto the drop target: source rgb=$sr,$sg,$sb"
  exit 1
fi
inset_w=$(((dw * 285 + 500) / 1000))
inset_h=$(((dh * 285 + 500) / 1000))
hint_w=$((dw - 2 * inset_w))
hint_h=$((dh - 2 * inset_h))
red_centre=$("$UMBRIEL_PIXEL_PROBE" "$SWAP_IMAGE" count 'r > 0.3 && g < 0.2 && b < 0.2' \
  "${hint_w}x${hint_h}+$((dx + inset_w))+$((dy + inset_h))")
red_top=$("$UMBRIEL_PIXEL_PROBE" "$SWAP_IMAGE" count 'r > 0.3 && g < 0.2 && b < 0.2' \
  "${dw}x${inset_h}+${dx}+${dy}")
if ((red_centre < hint_w * hint_h / 4)); then
  echo "the centre swap hint was missing: $red_centre red pixels in ${hint_w}x${hint_h}"
  exit 1
fi
if ((red_top > dw * inset_h / 20)); then
  echo "the centre hint leaked into the target's side/top strip: $red_top red pixels"
  exit 1
fi
if [[ $(box "$src") != "$sx $sy $sw $sh" ]]; then
  echo "the held tile left its dwindle slot at the centre hint"
  exit 1
fi

pointer_release
"$UMBRIEL" settle
if [[ $(box "$src") != "$dx $dy $dw $dh" ]]; then
  echo "the centre drop did not give the dragged tile the target's exact box: $(box "$src")"
  exit 1
fi
if [[ $(box "$dst") != "$sx $sy $sw $sh" ]]; then
  echo "the centre drop did not give the target the dragged tile's exact box: $(box "$dst")"
  exit 1
fi

# A drag that never leaves the held tile is a no-op: no hint and no reorder.
read -r nx ny nw nh < <(box "$src")
before="$(box "$src")|$(box "$dst")"
pointer_hold "$OUTPUT_W" "$OUTPUT_H" move $((nx + nw / 2)) $((ny + nh / 2)) mod logo press "$BTN_LEFT" \
  move $((nx + nw / 2 + 10)) $((ny + nh / 2 + 10)) -- release "$BTN_LEFT" mod none
"$UMBRIEL" settle
grim "$NOOP_IMAGE"
red_noop=$("$UMBRIEL_PIXEL_PROBE" "$NOOP_IMAGE" count 'r > 0.3 && g < 0.2 && b < 0.2' "${nw}x${nh}+${nx}+${ny}")
if ((red_noop > nw * nh / 20)); then
  echo "a self-drop drew an insert hint: $red_noop red pixels"
  exit 1
fi
pointer_release
"$UMBRIEL" settle
after="$(box "$src")|$(box "$dst")"
if [[ $after != "$before" ]]; then
  echo "a self-drop changed the layout: $before became $after"
  exit 1
fi

# A fullscreen tile and a normal tile exchange slots and fullscreen state in
# both directions.
other=$src
spotlight=$dst
other_box=$(box "$other")
"$UMBRIEL" msg window-focus "$(win "$spotlight" | jq -r '.id')" > /dev/null
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
for _ in $(seq 100); do
  [[ $(current_fullscreen "$spotlight") == true && $(box "$spotlight") == "0 0 $OUTPUT_W $OUTPUT_H" ]] && break
  sleep 0.05
done
if [[ $(current_fullscreen "$spotlight") != true || $(box "$spotlight") != "0 0 $OUTPUT_W $OUTPUT_H" ]]; then
  echo "the dwindle target did not become fullscreen: $(win "$spotlight")"
  exit 1
fi
read -r ox oy ow oh <<< "$other_box"
swap_fullscreen() {
  pointer_hold "$OUTPUT_W" "$OUTPUT_H" \
    move $((OUTPUT_W / 2)) $((OUTPUT_H / 2)) mod logo press "$BTN_LEFT" -- \
    move $((ox + ow / 2)) $((oy + oh / 2)) release "$BTN_LEFT" mod none
  pointer_release
  "$UMBRIEL" settle
}
swap_fullscreen
for _ in $(seq 100); do
  [[ $(fullscreen_of "$other") == true && $(box "$other") == "0 0 $OUTPUT_W $OUTPUT_H" \
    && $(fullscreen_of "$spotlight") == false && $(box "$spotlight") == "$other_box" ]] && break
  sleep 0.05
done
if [[ $(fullscreen_of "$other") != true || $(fullscreen_of "$spotlight") != false ]]; then
  echo "the fullscreen state did not exchange with the slot: $(win "$other") / $(win "$spotlight")"
  exit 1
fi
if [[ $(box "$other") != "0 0 $OUTPUT_W $OUTPUT_H" || $(box "$spotlight") != "$other_box" ]]; then
  echo "the fullscreen swap did not exchange boxes: $(box "$other") / $(box "$spotlight")"
  exit 1
fi
# The new fullscreen tile now targets the normal slot, restoring both states.
swap_fullscreen
for _ in $(seq 100); do
  [[ $(fullscreen_of "$spotlight") == true && $(box "$spotlight") == "0 0 $OUTPUT_W $OUTPUT_H" \
    && $(fullscreen_of "$other") == false && $(box "$other") == "$other_box" ]] && break
  sleep 0.05
done
if [[ $(fullscreen_of "$spotlight") != true || $(fullscreen_of "$other") != false ]]; then
  echo "the return swap did not restore the fullscreen state: $(win "$other") / $(win "$spotlight")"
  exit 1
fi
if [[ $(box "$spotlight") != "0 0 $OUTPUT_W $OUTPUT_H" || $(box "$other") != "$other_box" ]]; then
  echo "the return swap did not restore the boxes: $(box "$other") / $(box "$spotlight")"
  exit 1
fi

echo "the dwindle tile stayed parked through side, centre, self, and fullscreen swaps"
