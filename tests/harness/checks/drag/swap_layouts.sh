#!/usr/bin/env bash
# harness: outputs=2
# Swap mode exchanges slots between different tiled layouts on different
# outputs, including the fullscreen state, in both directions.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly BTN_LEFT=272
readonly OUTPUT_LAYOUT_W=2560
readonly OUTPUT_LAYOUT_H=720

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
mode = "dwindle"
[layout.scrolling]
default_extent_fraction = 0.5
center_focused = "never"
[appearance]
title_bar.mode = "off"
[appearance.shadow]
enabled = false

[[window_rule]]
match.title = "^swap-layout-a$"
default_output = "HEADLESS-1"
[[window_rule]]
match.title = "^swap-layout-b$"
default_output = "HEADLESS-2"
[[window_rule]]
match.title = "^swap-layout-c$"
default_output = "HEADLESS-2"
EOF
"$UMBRIEL" msg config-reload > /dev/null

for name in a b c; do
  foot --config=/dev/null --override=colors-dark.background=000000 \
    --title="swap-layout-$name" sh -c 'sleep 120' > /dev/null 2>&1 &
done
for _ in $(seq 60); do
  [[ $("$UMBRIEL" windows --json | jq 'length') -eq 3 ]] && break
  sleep 0.25
done
"$UMBRIEL" settle

win() {
  "$UMBRIEL" windows --json | jq -c --arg title "$1" '.[] | select(.title == $title)'
}
box() {
  win "$1" | jq -r '"\(.x) \(.y) \(.w) \(.h)"'
}
workspace_of() {
  win "$1" | jq -r '.workspace'
}
fullscreen_of() {
  win "$1" | jq -r '.fullscreen'
}
centre() {
  local x y w h
  read -r x y w h < <(box "$1")
  echo $((x + w / 2)) $((y + h / 2))
}

a_box=$(box swap-layout-a)
b_box=$(box swap-layout-b)
c_box=$(box swap-layout-c)
a_ws=$(workspace_of swap-layout-a)
b_ws=$(workspace_of swap-layout-b)
c_ws=$(workspace_of swap-layout-c)
read -r ax ay < <(centre swap-layout-a)
read -r bx by < <(centre swap-layout-b)

# Scrolling on one output, dwindle on the other.
pointer_hold "$OUTPUT_LAYOUT_W" "$OUTPUT_LAYOUT_H" move "$ax" "$ay" mod logo press "$BTN_LEFT" \
  move "$bx" "$by" -- release "$BTN_LEFT" mod none
"$UMBRIEL" settle
pointer_release
"$UMBRIEL" settle
if [[ $(box swap-layout-a) != "$b_box" || $(box swap-layout-b) != "$a_box" ]]; then
  echo "the cross-layout drop did not exchange the slots: a=$(box swap-layout-a) b=$(box swap-layout-b)"
  exit 1
fi
if [[ $(workspace_of swap-layout-a) != "$b_ws" || $(workspace_of swap-layout-b) != "$a_ws" ]]; then
  echo "the cross-layout drop did not exchange the workspaces"
  exit 1
fi
if [[ $(box swap-layout-c) != "$c_box" || $(workspace_of swap-layout-c) != "$c_ws" ]]; then
  echo "the cross-layout drop disturbed the sibling tile: c=$(box swap-layout-c)"
  exit 1
fi

# Now A is on the dwindle output and B on the scrolling output. Fullscreen A,
# then swap B back into A's fullscreen slot; the state must travel with it.
a_id=$(win swap-layout-a | jq -r '.id')
"$UMBRIEL" msg window-focus "$a_id" > /dev/null
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
"$UMBRIEL" settle
if [[ $(fullscreen_of swap-layout-a) != true ]]; then
  echo "the dwindle target did not become fullscreen"
  exit 1
fi
a_full_box=$(box swap-layout-a)
b_box=$(box swap-layout-b)
a_ws=$(workspace_of swap-layout-a)
b_ws=$(workspace_of swap-layout-b)
read -r ax ay < <(centre swap-layout-a)
read -r bx by < <(centre swap-layout-b)

pointer_hold "$OUTPUT_LAYOUT_W" "$OUTPUT_LAYOUT_H" move "$bx" "$by" mod logo press "$BTN_LEFT" \
  move "$ax" "$ay" -- release "$BTN_LEFT" mod none
"$UMBRIEL" settle
pointer_release
"$UMBRIEL" settle
if [[ $(fullscreen_of swap-layout-b) != true || $(fullscreen_of swap-layout-a) != false ]]; then
  echo "the fullscreen state did not cross the layouts: a=$(fullscreen_of swap-layout-a) b=$(fullscreen_of swap-layout-b)"
  exit 1
fi
if [[ $(box swap-layout-b) != "$a_full_box" || $(box swap-layout-a) != "$b_box" ]]; then
  echo "the fullscreen cross-layout drop did not exchange the slots: a=$(box swap-layout-a) b=$(box swap-layout-b)"
  exit 1
fi
if [[ $(workspace_of swap-layout-a) != "$b_ws" || $(workspace_of swap-layout-b) != "$a_ws" ]]; then
  echo "the fullscreen cross-layout drop did not exchange the workspaces"
  exit 1
fi
if [[ $(box swap-layout-c) != "$c_box" || $(workspace_of swap-layout-c) != "$c_ws" ]]; then
  echo "the fullscreen cross-layout drop disturbed the sibling tile: c=$(box swap-layout-c)"
  exit 1
fi

echo "the swap moved scrolling, dwindle, and fullscreen state across outputs without disturbing siblings"
