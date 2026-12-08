#!/usr/bin/env bash
# An edge drag grows a column no wider than maximizing it, while Mod+right-drag still makes it wider than the output.
# A column already wider than the output only shrinks by what an edge drag takes from it.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = false

[input]
tiled_edge_resize = true
EOF
"$UMBRIEL" msg config-reload > /dev/null

foot --title=wide sh -c 'sleep 120' > /dev/null 2>&1 &
await_window wide
"$UMBRIEL" settle > /dev/null

width() { window_by_title wide | jq -r '.w'; }

"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" settle > /dev/null
maximized=$(width)
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" settle > /dev/null

# Both drags take the right edge to the output's edge; the centered column grows on both sides, past the output.
window=$(window_by_title wide)
x=$(jq -r '.x + .w + 3' <<< "$window")
y=$(jq -r '.y + (.h / 2 | floor)' <<< "$window")
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$x" "$y" press 272 move 1100 "$y" move 1279 "$y" release 272
"$UMBRIEL" settle > /dev/null
if [[ $(width) -ne $maximized ]]; then
  echo "an edge drag widened the column to $(width) instead of the maximized $maximized"
  exit 1
fi

window=$(window_by_title wide)
x=$(jq -r '.x + .w - 20' <<< "$window")
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$x" "$y" mod logo press 273 move 1100 "$y" move 1279 "$y" release 273 mod none
"$UMBRIEL" settle > /dev/null
if [[ $(width) -le $maximized ]]; then
  echo "Mod+right-drag stopped at $(width), no wider than the maximized $maximized"
  exit 1
fi

"$UMBRIEL" msg window-set-primary-extent 1.5 > /dev/null
"$UMBRIEL" settle > /dev/null
window=$(window_by_title wide)
wide=$(width)
x=$(jq -r '.x + 2' <<< "$window")
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$x" "$y" press 272 move $((x + 5)) "$y" move $((x + 10)) "$y" release 272
"$UMBRIEL" settle > /dev/null
if [[ $(width) -ne $((wide - 10)) ]]; then
  echo "a 10 px edge drag took a column wider than the output from $wide to $(width)"
  exit 1
fi
