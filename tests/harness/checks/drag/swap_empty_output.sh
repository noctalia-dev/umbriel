#!/usr/bin/env bash
# harness: outputs=2
# An overlay-layer panel on an otherwise empty output must not steal a swap-mode drop. The compositor owns targeting
# during a tiled move, so pointing anywhere in the empty workspace still targets that output's active workspace.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly BTN_LEFT=272
readonly OUTPUT_LAYOUT_W=2560
readonly OUTPUT_LAYOUT_H=720
readonly LAYER_CLIENT="${UMBRIEL_LAYER_CLIENT:-./build-debug/tests/layer-client}"
readonly PANEL_LOG="$UMBRIEL_RUNTIME_DIR/empty-output-panel.log"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false
[input]
client_window_drag = false
[input.focus]
follows_mouse = "always"
hover_raises = true
[layout]
mode = "dwindle"
drag_move_swap = true
gap = 0
[appearance]
title_bar.mode = "off"
border_width = 0
outer_border_width = 0
corner_radius = 0
[appearance.shadow]
enabled = false

[[window_rule]]
match.title = "^cross-empty-panel$"
default_output = "HEADLESS-1"
EOF
"$UMBRIEL" msg config-reload > /dev/null

output_origin() {
  "$UMBRIEL" outputs |
    awk -v name="$1" '$1 == name { found = 1; next } found && /Position:/ { split($2, p, ","); print p[1], p[2]; exit }'
}

win() {
  "$UMBRIEL" windows --json | jq -c --arg title "$1" '.[] | select(.title == $title)'
}
box() {
  win "$1" | jq -r '"\(.x) \(.y) \(.w) \(.h)"'
}
workspace_of() {
  win "$1" | jq -r '.workspace'
}

"$LAYER_CLIENT" HEADLESS-2 0 overlay-layer > "$PANEL_LOG" 2>&1 &
for _ in $(seq 40); do
  grep -q '^ready$' "$PANEL_LOG" && break
  sleep 0.1
done
grep -q '^ready$' "$PANEL_LOG" || {
  echo "the destination panel did not map: $(< "$PANEL_LOG")"
  exit 1
}

foot --config=/dev/null --override=colors-dark.background=000000 \
  --title="cross-empty-panel" sh -c 'sleep 120' > /dev/null 2>&1 &
for _ in $(seq 60); do
  [[ -n $(win cross-empty-panel) ]] && break
  sleep 0.25
done
[[ -n $(win cross-empty-panel) ]] || {
  echo "the source window did not map"
  exit 1
}
"$UMBRIEL" settle

read -r target_x_origin target_y_origin < <(output_origin HEADLESS-2)
if [[ -z ${target_x_origin:-} || -z ${target_y_origin:-} ]]; then
  echo "could not resolve the empty output's origin"
  exit 1
fi
# The layer-client overlay square covers the top-left 200x200 of HEADLESS-2.
target_x=$((target_x_origin + 100))
target_y=$((target_y_origin + 100))
if "$UMBRIEL" windows --json | jq -e '.[] | select(.output == "HEADLESS-2")' > /dev/null; then
  echo "the destination output was not empty"
  exit 1
fi
[[ $(workspace_of cross-empty-panel) == HEADLESS-1:* ]] || {
  echo "the source window was not on HEADLESS-1: $(workspace_of cross-empty-panel)"
  exit 1
}

before=$(box cross-empty-panel)
read -r sx sy sw sh <<< "$before"
source_x=$((sx + sw / 2))
source_y=$((sy + sh / 2))

pointer_hold "$OUTPUT_LAYOUT_W" "$OUTPUT_LAYOUT_H" \
  move "$source_x" "$source_y" mod logo press "$BTN_LEFT" -- \
  move "$target_x" "$target_y" mark panel hold \
  release "$BTN_LEFT" mod none

pointer_step panel
"$UMBRIEL" settle > /dev/null
if [[ $(box cross-empty-panel) != "$before" ]]; then
  echo "the held window left its source slot before release: $(box cross-empty-panel)"
  exit 1
fi

pointer_release
"$UMBRIEL" settle
workspace=$(workspace_of cross-empty-panel)
if [[ $workspace != HEADLESS-2:* ]]; then
  echo "a drop over the destination panel returned the window to its source workspace: $workspace"
  exit 1
fi
if [[ $(box cross-empty-panel) != "$target_x_origin $target_y_origin 1280 720" ]]; then
  echo "the empty destination workspace did not give the window the full output: $(box cross-empty-panel)"
  exit 1
fi

echo "a swap-mode drop over a panel on an empty output still landed there"
