#!/usr/bin/env bash
# harness: outputs=2
# Swap mode in scrolling and master: the centre hint exchanges slots, a self
# drop is a no-op, and side targets stay parked and draw the live between-window hint.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly BTN_LEFT=272
readonly OUTPUT_LAYOUT_W=2560
readonly OUTPUT_LAYOUT_H=720
readonly SCROLL_IMAGE="$UMBRIEL_RUNTIME_DIR/swap-scroll.png"
readonly SIDE_IMAGE="$UMBRIEL_RUNTIME_DIR/swap-side.png"
readonly MASTER_IMAGE="$UMBRIEL_RUNTIME_DIR/swap-master.png"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false
[input]
client_window_drag = false
[input.focus]
follows_mouse = "always"
hover_raises = true
[layout]
drag_move_swap = true
gap = 0
[output.HEADLESS-1.layout]
mode = "scrolling"
[output.HEADLESS-2.layout]
mode = "master"
[layout.scrolling]
default_extent_fraction = 0.3
center_focused = "never"
[layout.master]
default_width_fraction = 0.5
[appearance]
title_bar.mode = "off"
border_width = 0
outer_border_width = 0
corner_radius = 0
drag_opacity = 0.0
[appearance.shadow]
enabled = false
[colors]
backdrop = "#00FF00FF"
insert_hint = "#FF0000FF"

[[window_rule]]
match.title = "^scroll-swap-"
default_output = "HEADLESS-1"
[[window_rule]]
match.title = "^master-swap-"
default_output = "HEADLESS-2"
EOF
"$UMBRIEL" msg config-reload > /dev/null

for name in a b c; do
  foot --config=/dev/null --override=colors-dark.background=000000 \
    --title="scroll-swap-$name" sh -c 'sleep 120' > /dev/null 2>&1 &
done
for name in a b; do
  foot --config=/dev/null --override=colors-dark.background=000000 \
    --title="master-swap-$name" sh -c 'sleep 120' > /dev/null 2>&1 &
done
for _ in $(seq 80); do
  [[ $("$UMBRIEL" windows --json | jq 'length') -eq 5 ]] && break
  sleep 0.25
done
"$UMBRIEL" settle

win() {
  "$UMBRIEL" windows --json | jq -c --arg title "$1" '.[] | select(.title == $title)'
}
box() {
  win "$1" | jq -r '"\(.x) \(.y) \(.w) \(.h)"'
}
centre() {
  local x y w h
  read -r x y w h < <(box "$1")
  echo $((x + w / 2)) $((y + h / 2))
}
hint_box() {
  local x y w h
  read -r x y w h < <(box "$1")
  local inset_w=$(((w * 285 + 500) / 1000))
  local inset_h=$(((h * 285 + 500) / 1000))
  echo "$((x + inset_w)) $((y + inset_h)) $((w - 2 * inset_w)) $((h - 2 * inset_h))"
}

# One centre swap in scrolling.
a_box=$(box scroll-swap-a)
b_box=$(box scroll-swap-b)
read -r ax ay < <(centre scroll-swap-a)
read -r bx by < <(centre scroll-swap-b)
pointer_hold "$OUTPUT_LAYOUT_W" "$OUTPUT_LAYOUT_H" move "$ax" "$ay" mod logo press "$BTN_LEFT" \
  move "$bx" "$by" -- release "$BTN_LEFT" mod none
"$UMBRIEL" settle
grim "$SCROLL_IMAGE"
read -r hx hy hw hh < <(hint_box scroll-swap-b)
hint=$("$UMBRIEL_PIXEL_PROBE" "$SCROLL_IMAGE" count 'r > 0.9 && g < 0.2 && b < 0.2' \
  "${hw}x${hh}+${hx}+${hy}")
if ((hint < hw * hh / 2)); then
  echo "the scrolling centre hint was missing: $hint red pixels in ${hw}x${hh}"
  exit 1
fi
pointer_release
"$UMBRIEL" settle
if [[ $(box scroll-swap-a) != "$b_box" || $(box scroll-swap-b) != "$a_box" ]]; then
  echo "the scrolling centre drop did not exchange the columns: a=$(box scroll-swap-a) b=$(box scroll-swap-b)"
  exit 1
fi

# A side target keeps the source parked and draws the live between-window
# rectangle. Release anchors beside the same neighbor after the source leaves.
read -r cx cy < <(centre scroll-swap-c)
c_box=$(box scroll-swap-c)
target_title=$("$UMBRIEL" windows --json \
  | jq -r '.[] | select(.title | startswith("scroll-swap-")) | select(.title != "scroll-swap-c") | "\(.x) \(.title)"' \
  | sort -n | tail -1 | cut -d' ' -f2-)
read -r ax ay aw ah < <(box "$target_title")
target_x=$((ax + 20))
target_y=$((ay + ah / 2))
pointer_hold "$OUTPUT_LAYOUT_W" "$OUTPUT_LAYOUT_H" move "$cx" "$cy" mod logo press "$BTN_LEFT" \
  move "$target_x" "$target_y" -- release "$BTN_LEFT" mod none
"$UMBRIEL" settle
if (($(win scroll-swap-c | jq -r '.column') < 0)); then
  echo "the scrolling side target detached the parked source"
  exit 1
fi
if [[ $(box scroll-swap-c) != "$c_box" ]]; then
  echo "the parked scrolling source moved during the side drag"
  exit 1
fi
grim "$SIDE_IMAGE"
hint=$("$UMBRIEL_PIXEL_PROBE" "$SIDE_IMAGE" bbox 'r > 0.9 && g < 0.2 && b < 0.2')
if [[ ${hint:-0 0 0 0} == "0 0 0 0" ]]; then
  echo "the scrolling side drag drew no insert hint"
  exit 1
fi
read -r hx _ hw _ <<< "$hint"
hint_centre=$((hx + hw / 2))
if ((hint_centre < ax - 2 || hint_centre > ax + 2)); then
  echo "the scrolling side hint is not at the live gap before $target_title: hint centre $hint_centre, gap $ax"
  exit 1
fi
pointer_release
"$UMBRIEL" settle
source_column=$(win scroll-swap-c | jq -r '.column')
target_column=$(win "$target_title" | jq -r '.column')
if ((source_column != target_column - 1)); then
  echo "the scrolling side drop did not land before $target_title: source=$source_column target=$target_column"
  exit 1
fi

# Make a two-row column, then drag the remaining column to its row boundary.
# The hint must sit on the live boundary and the source must land between the
# two rows.
mapfile -t scroll_order < <("$UMBRIEL" windows --json \
  | jq -r '.[] | select(.title | startswith("scroll-swap-")) | "\(.x) \(.title)"' \
  | sort -n | cut -d' ' -f2-)
left_title=${scroll_order[0]}
middle_title=${scroll_order[1]}
right_title=${scroll_order[2]}
left_id=$(win "$left_title" | jq -r '.id')
"$UMBRIEL" msg window-focus "$left_id" > /dev/null
"$UMBRIEL" msg window-consume-right > /dev/null
"$UMBRIEL" settle
top_title=$left_title
second_title=$middle_title
read -r top_x top_y top_w top_h < <(box "$top_title")
read -r second_x second_y second_w second_h < <(box "$second_title")
if ((top_y > second_y)); then
  top_title=$middle_title
  second_title=$left_title
  read -r top_x top_y top_w top_h < <(box "$top_title")
  read -r second_x second_y second_w second_h < <(box "$second_title")
fi
boundary_y=$((top_y + top_h))
row_x=$((top_x + top_w / 2))
read -r sx sy sw sh < <(box "$right_title")
source_before=$(box "$right_title")
pointer_hold "$OUTPUT_LAYOUT_W" "$OUTPUT_LAYOUT_H" move $((sx + sw / 2)) $((sy + sh / 2)) mod logo press "$BTN_LEFT" \
  move "$row_x" "$boundary_y" -- release "$BTN_LEFT" mod none
"$UMBRIEL" settle
if (($(win "$right_title" | jq -r '.column') < 0)); then
  echo "the scrolling row target detached the parked source"
  exit 1
fi
if [[ $(box "$right_title") != "$source_before" ]]; then
  echo "the parked scrolling source moved during the row drag"
  exit 1
fi
grim "$SIDE_IMAGE"
hint=$("$UMBRIEL_PIXEL_PROBE" "$SIDE_IMAGE" bbox 'r > 0.9 && g < 0.2 && b < 0.2')
if [[ ${hint:-0 0 0 0} == "0 0 0 0" ]]; then
  echo "the scrolling row drag drew no insert hint"
  exit 1
fi
read -r _ hy _ hh <<< "$hint"
hint_centre_y=$((hy + hh / 2))
if ((hint_centre_y < boundary_y - 2 || hint_centre_y > boundary_y + 2)); then
  echo "the scrolling row hint is not at the live boundary: hint centre $hint_centre_y, boundary $boundary_y"
  exit 1
fi
pointer_release
"$UMBRIEL" settle
left_x=$(win "$left_title" | jq -r '.x')
left_y=$(win "$left_title" | jq -r '.y')
middle_x=$(win "$middle_title" | jq -r '.x')
middle_y=$(win "$middle_title" | jq -r '.y')
right_x=$(win "$right_title" | jq -r '.x')
right_y=$(win "$right_title" | jq -r '.y')
if ((right_x != left_x || right_x != middle_x)); then
  echo "the scrolling row drop did not land in the target column: left=$left_x middle=$middle_x right=$right_x"
  exit 1
fi
low_y=$left_y
high_y=$middle_y
if ((low_y > high_y)); then
  low_y=$middle_y
  high_y=$left_y
fi
if ((right_y <= low_y)); then
  echo "the scrolling row drop did not land between the two rows: left=$left_y right=$right_y middle=$middle_y"
  exit 1
fi
if ((right_y >= high_y)); then
  echo "the scrolling row drop did not land between the two rows: left=$left_y right=$right_y middle=$middle_y"
  exit 1
fi

# Inside one column the hint is the destination row, not a gap between rows.
# The boundary next to the source is a no-op but still draws the source's row.
mapfile -t column_rows < <("$UMBRIEL" windows --json \
  | jq -r '.[] | select(.title | startswith("scroll-swap-")) | "\(.y) \(.title)"' \
  | sort -n | cut -d' ' -f2-)
top_title=${column_rows[0]}
second_title=${column_rows[1]}
bottom_title=${column_rows[2]}
read -r top_x top_y top_w top_h < <(box "$top_title")
read -r second_x second_y second_w second_h < <(box "$second_title")
second_half="$second_x $second_y $second_w $((second_h / 2))"
top_box=$(box "$top_title")
pointer_hold "$OUTPUT_LAYOUT_W" "$OUTPUT_LAYOUT_H" move $((top_x + top_w / 2)) $((top_y + top_h / 2)) mod logo press "$BTN_LEFT" \
  -- move $((top_x + top_w / 2)) "$second_y" mark noop hold release "$BTN_LEFT" mod none
pointer_step noop
"$UMBRIEL" settle
grim "$SIDE_IMAGE"
hint=$("$UMBRIEL_PIXEL_PROBE" "$SIDE_IMAGE" bbox 'r > 0.9 && g < 0.2 && b < 0.2')
if [[ ${hint:-0 0 0 0} != "$second_half" ]]; then
  echo "the same-column no-op hint did not draw above the next row: $hint, expected $second_half"
  exit 1
fi
pointer_release
"$UMBRIEL" settle
if [[ $(box "$top_title") != "$top_box" ]]; then
  echo "the same-column no-op moved the source"
  exit 1
fi

read -r bottom_x bottom_y bottom_w bottom_h < <(box "$bottom_title")
bottom_box="$bottom_x $bottom_y $bottom_w $bottom_h"
bottom_half="$bottom_x $((bottom_y + bottom_h / 2)) $bottom_w $((bottom_h - bottom_h / 2))"
pointer_hold "$OUTPUT_LAYOUT_W" "$OUTPUT_LAYOUT_H" move $((top_x + top_w / 2)) $((top_y + top_h / 2)) mod logo press "$BTN_LEFT" \
  -- move $((top_x + top_w / 2)) $((OUTPUT_LAYOUT_H - 2)) mark row hold release "$BTN_LEFT" mod none
pointer_step row
"$UMBRIEL" settle
grim "$SIDE_IMAGE"
hint=$("$UMBRIEL_PIXEL_PROBE" "$SIDE_IMAGE" bbox 'r > 0.9 && g < 0.2 && b < 0.2')
if [[ ${hint:-0 0 0 0} != "$bottom_half" ]]; then
  echo "the same-column move hint is not the bottom half of the destination row: $hint, expected $bottom_half"
  exit 1
fi
pointer_release
"$UMBRIEL" settle
if [[ $(box "$top_title") != "$bottom_box" ]]; then
  echo "the same-column move did not land in the destination row: $(box "$top_title"), expected $bottom_box"
  exit 1
fi

# One centre swap in master.
a_box=$(box master-swap-a)
b_box=$(box master-swap-b)
read -r ax ay < <(centre master-swap-a)
read -r bx by < <(centre master-swap-b)
pointer_hold "$OUTPUT_LAYOUT_W" "$OUTPUT_LAYOUT_H" move "$ax" "$ay" mod logo press "$BTN_LEFT" \
  move "$bx" "$by" -- release "$BTN_LEFT" mod none
"$UMBRIEL" settle
grim "$MASTER_IMAGE"
read -r hx hy hw hh < <(hint_box master-swap-b)
hint=$("$UMBRIEL_PIXEL_PROBE" "$MASTER_IMAGE" count 'r > 0.9 && g < 0.2 && b < 0.2' \
  "${hw}x${hh}+${hx}+${hy}")
if ((hint < hw * hh / 2)); then
  echo "the master centre hint was missing: $hint red pixels in ${hw}x${hh}"
  exit 1
fi
pointer_release
"$UMBRIEL" settle
if [[ $(box master-swap-a) != "$b_box" || $(box master-swap-b) != "$a_box" ]]; then
  echo "the master centre drop did not exchange the slots: a=$(box master-swap-a) b=$(box master-swap-b)"
  exit 1
fi

# A master side target also keeps the source parked and draws the live
# between-window hint.
read -r ax ay < <(centre master-swap-a)
a_box=$(box master-swap-a)
read -r bx by bw bh < <(box master-swap-b)
pointer_hold "$OUTPUT_LAYOUT_W" "$OUTPUT_LAYOUT_H" move "$ax" "$ay" mod logo press "$BTN_LEFT" \
  move $((bx + 20)) $((by + bh / 2)) -- release "$BTN_LEFT" mod none
"$UMBRIEL" settle
if [[ $(box master-swap-a) != "$a_box" ]]; then
  echo "the parked master source moved during the side drag"
  exit 1
fi
grim "$SIDE_IMAGE"
hint=$("$UMBRIEL_PIXEL_PROBE" "$SIDE_IMAGE" bbox 'r > 0.9 && g < 0.2 && b < 0.2')
if [[ ${hint:-0 0 0 0} == "0 0 0 0" ]]; then
  echo "the master side drag drew no insert hint"
  exit 1
fi
pointer_release
"$UMBRIEL" settle
if [[ $(box master-swap-a) == "$a_box" ]]; then
  echo "the master side drop did not move the parked source"
  exit 1
fi

# A same-column move in the master stack shows the destination row too.
foot --config=/dev/null --override=colors-dark.background=000000 \
  --title="master-swap-c" sh -c 'sleep 120' > /dev/null 2>&1 &
for _ in $(seq 60); do
  [[ $("$UMBRIEL" windows --json | jq 'length') -eq 6 ]] && break
  sleep 0.25
done
"$UMBRIEL" settle
mapfile -t master_rows < <("$UMBRIEL" windows --json \
  | jq -r '.[] | select(.title | startswith("master-swap-")) | select(.h < 720) | "\(.y) \(.title)"' \
  | sort -n | cut -d' ' -f2-)
stack_top=${master_rows[0]}
stack_bottom=${master_rows[1]}
read -r sx sy sw sh < <(box "$stack_top")
read -r bx by bw bh < <(box "$stack_bottom")
stack_bottom_box="$bx $by $bw $bh"
stack_bottom_half="$bx $((by + bh / 2)) $bw $((bh - bh / 2))"
pointer_hold "$OUTPUT_LAYOUT_W" "$OUTPUT_LAYOUT_H" move $((sx + sw / 2)) $((sy + sh / 2)) mod logo press "$BTN_LEFT" \
  -- move $((sx + sw / 2)) $((OUTPUT_LAYOUT_H - 2)) mark stack hold release "$BTN_LEFT" mod none
pointer_step stack
"$UMBRIEL" settle
grim "$SIDE_IMAGE"
hint=$("$UMBRIEL_PIXEL_PROBE" "$SIDE_IMAGE" bbox 'r > 0.9 && g < 0.2 && b < 0.2')
if [[ ${hint:-0 0 0 0} != "$stack_bottom_half" ]]; then
  echo "the master stack move hint is not the bottom half of the destination row: $hint, expected $stack_bottom_half"
  exit 1
fi
pointer_release
"$UMBRIEL" settle
if [[ $(box "$stack_top") != "$stack_bottom_box" ]]; then
  echo "the master stack move did not land in the destination row: $(box "$stack_top"), expected $stack_bottom_box"
  exit 1
fi

echo "scrolling and master swapped centres, ignored self drops, and kept side hints parked"
