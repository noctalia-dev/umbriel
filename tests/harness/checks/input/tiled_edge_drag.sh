#!/usr/bin/env bash
# A plain drag on a tile gap resizes the visible layout, including tiled scratchpads, but not through a modal
# floating scratchpad or a fullscreen window's backdrop.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly BTN_LEFT=272

# The pad opens small in a corner, clear of the gap, and draws no dim over it.
cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[animation.scratchpad]
dim = 0.0

[[scratchpad]]
name = "corner"

[[scratchpad]]
name = "tiles"
modal = true
layout.mode = "dwindle"

[[window_rule]]
match.title = "^border-pad$"
default_scratchpad = "corner"
default_floating_size_px = { width = 200, height = 150 }
default_position = { x = 20, y = 20, anchor = "top_left" }

[[window_rule]]
match.title = "^border-tile-"
default_scratchpad = "tiles"
EOF
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg workspace-set-layout dwindle > /dev/null

spawn_client() {
  RESIZE_FILL_COLOR=0xFF5577AA "$UMBRIEL_UNMAP_CLIENT" "$1" 400 300 > "$UMBRIEL_RUNTIME_DIR/$1.log" 2>&1 &
  await_window "$1"
}

spawn_client border-a
spawn_client border-b
"$UMBRIEL" settle > /dev/null

width() { window_by_title "${1:-border-a}" | jq -r '.w'; }

# Drags to the right from the gap left of a tile.
drag_gap() {
  local b x y delta=${2:-80}
  b=$(window_by_title "${1:-border-b}")
  x=$(jq -r '.x - 3' <<< "$b")
  y=$(jq -r '.y + (.h / 2 | floor)' <<< "$b")
  "$UMBRIEL_POINTER_CLIENT" 1280 720 move "$x" "$y" press "$BTN_LEFT" move $((x + delta / 2)) "$y" move $((x + delta)) "$y" \
    release "$BTN_LEFT"
  "$UMBRIEL" settle > /dev/null
}

before=$(width)
drag_gap
if [[ $(width) -ne $before ]]; then
  echo "a gap drag resized with tiled_edge_resize off: $before to $(width)"
  exit 1
fi

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[input]
tiled_edge_resize = true
EOF
"$UMBRIEL" msg config-reload > /dev/null

drag_gap
widened=$(width)
if ((widened <= before + 40)); then
  echo "a gap drag did not widen border-a: $before to $widened"
  exit 1
fi

spawn_client border-pad
"$UMBRIEL" msg scratchpad-toggle corner > /dev/null
"$UMBRIEL" settle > /dev/null
drag_gap
if [[ $(width) -ne $widened || $(window_by_title border-pad | jq -r .visible) != false ]]; then
  echo "a modal backdrop press resized border-a or did not dismiss the pad: $widened to $(width)"
  exit 1
fi

# The modal pad owns its tile gap even with a dim backdrop, and the non-modal pad keeps its own edges when the
# underlying workspace has keyboard focus. Neither drag may resize the ordinary workspace or dismiss the pad.
sed -i 's/^dim = 0.0$/dim = 0.35/' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
spawn_client border-tile-a
spawn_client border-tile-b
"$UMBRIEL" msg scratchpad-toggle tiles > /dev/null
"$UMBRIEL" settle > /dev/null
for modal in true false; do
  if [[ $modal == false ]]; then
    sed -i 's/^modal = true$/modal = false/' "$UMBRIEL_CONFIG"
    "$UMBRIEL" msg config-reload > /dev/null
    "$UMBRIEL" msg window-focus "$(window_by_title border-a | jq -r .id)" > /dev/null
    "$UMBRIEL" settle > /dev/null
    if [[ $(window_by_title border-a | jq -r .active) != true \
        || $(window_by_title border-tile-a | jq -r .visible) != true ]]; then
      echo "non-modal pad was not visible with background focus: $("$UMBRIEL" windows --json)"
      exit 1
    fi
  fi
  pad_before=$(width border-tile-a)
  drag_gap border-tile-b 120
  pad_after=$(width border-tile-a)
  if ((pad_after <= pad_before + 40)) \
      || [[ $(width) -ne $widened || $(window_by_title border-tile-a | jq -r .visible) != true ]]; then
    echo "tiled scratchpad gap drag failed (modal=$modal): $("$UMBRIEL" windows --json)"
    exit 1
  fi
done
"$UMBRIEL" msg scratchpad-toggle tiles > /dev/null

# A non-modal floating pad away from the gap must not block resizing the ordinary workspace.
sed -i '/^name = "corner"$/a modal = false' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg scratchpad-toggle corner > /dev/null
"$UMBRIEL" settle > /dev/null
ordinary_before=$(width)
drag_gap
ordinary_after=$(width)
if ((ordinary_after <= ordinary_before + 40)) || [[ $(window_by_title border-pad | jq -r .visible) != true ]]; then
  echo "a gap drag outside a non-modal scratchpad did not resize border-a: $ordinary_before to $ordinary_after"
  exit 1
fi
"$UMBRIEL" msg scratchpad-toggle corner > /dev/null

"$UMBRIEL_UNMAP_CLIENT" border-fs 300 200 > /dev/null 2>&1 &
await_window border-fs
"$UMBRIEL" msg window-focus "$(window_by_title border-fs | jq -r .id)" > /dev/null
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
"$UMBRIEL" settle > /dev/null
fullscreen_before=$(width)
drag_gap
if [[ $(width) -ne $fullscreen_before ]]; then
  echo "a gap drag on a fullscreen window's backdrop resized border-a: $fullscreen_before to $(width)"
  exit 1
fi
echo "gap drags resized ordinary and scratchpad tiles; covered gaps did not resize"
