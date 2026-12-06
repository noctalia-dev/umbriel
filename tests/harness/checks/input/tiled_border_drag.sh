#!/usr/bin/env bash
# A plain drag on the gap between two tiles resizes them, only with tiled_border_resize on, and not through a modal
# scratchpad or a fullscreen window's backdrop.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly BTN_LEFT=272

# The pad opens small in a corner, clear of the gap, and draws no dim over it.
cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[animation.scratchpad]
dim = 0.0

[[window_rule]]
match.title = "^border-pad$"
default_scratchpad = "default"
default_floating_size_px = { width = 200, height = 150 }
default_position = { x = 20, y = 20, anchor = "top_left" }
EOF
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg workspace-set-layout dwindle > /dev/null

foot --title=border-a sh -c 'sleep 120' > /dev/null 2>&1 &
await_window border-a
foot --title=border-b sh -c 'sleep 120' > /dev/null 2>&1 &
await_window border-b
"$UMBRIEL" settle > /dev/null

width() { window_by_title border-a | jq -r '.w'; }

# Drags 80px right from the middle of the gap left of border-b.
drag_gap() {
  local b x y
  b=$(window_by_title border-b)
  x=$(jq -r '.x - 3' <<< "$b")
  y=$(jq -r '.y + (.h / 2 | floor)' <<< "$b")
  "$UMBRIEL_POINTER_CLIENT" 1280 720 move "$x" "$y" press "$BTN_LEFT" move $((x + 40)) "$y" move $((x + 80)) "$y" \
    release "$BTN_LEFT"
  "$UMBRIEL" settle > /dev/null
}

before=$(width)
drag_gap
if [[ $(width) -ne $before ]]; then
  echo "a gap drag resized with tiled_border_resize off: $before to $(width)"
  exit 1
fi

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[input]
tiled_border_resize = true
EOF
"$UMBRIEL" msg config-reload > /dev/null

drag_gap
widened=$(width)
if ((widened <= before + 40)); then
  echo "a gap drag did not widen border-a: $before to $widened"
  exit 1
fi

foot --title=border-pad sh -c 'sleep 120' > /dev/null 2>&1 &
await_window border-pad
"$UMBRIEL" msg scratchpad-toggle > /dev/null
"$UMBRIEL" settle > /dev/null
drag_gap
if [[ $(width) -ne $widened ]]; then
  echo "a gap drag under a modal scratchpad resized border-a: $widened to $(width)"
  exit 1
fi

"$UMBRIEL_UNMAP_CLIENT" border-fs 300 200 > /dev/null 2>&1 &
await_window border-fs
"$UMBRIEL" msg window-focus "$(window_by_title border-fs | jq -r .id)" > /dev/null
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
"$UMBRIEL" settle > /dev/null
drag_gap
if [[ $(width) -ne $widened ]]; then
  echo "a gap drag on a fullscreen window's backdrop resized border-a: $widened to $(width)"
  exit 1
fi
echo "a gap drag widened border-a from $before to $widened; covered gaps did not resize"
