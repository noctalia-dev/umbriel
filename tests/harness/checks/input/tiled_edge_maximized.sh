#!/usr/bin/env bash
# A maximized tile keeps the clicks on its edge band, which an edge drag cannot move.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

cat >> "$UMBRIEL_CONFIG" <<'CFG'

[animation]
enabled = false

[input]
tiled_edge_resize = true

[layout]
mode = "dwindle"
CFG
"$UMBRIEL" msg config-reload > /dev/null

log=$UMBRIEL_RUNTIME_DIR/maximized.log
LOG_POINTER_INPUT=1 "$UMBRIEL_SEAT_LOG_CLIENT" maximized > "$log" 2>&1 &
await_window maximized
foot --title=beside sh -c 'sleep 120' > /dev/null 2>&1 &
await_window beside
"$UMBRIEL" msg window-focus "$(window_by_title maximized | jq -r '.id')" > /dev/null
"$UMBRIEL" msg window-toggle-maximize > /dev/null
"$UMBRIEL" settle > /dev/null

# The right edge borders the window beside it in the dwindle tree.
window=$(window_by_title maximized)
"$UMBRIEL_POINTER_CLIENT" 1280 720 move "$(jq -r '.x + .w - 2' <<< "$window")" "$(jq -r '.y + 300' <<< "$window")" \
  press 272 release 272
"$UMBRIEL" settle > /dev/null
clicks=$(grep -c '^pointer-button' "$log" || true)
if [[ $clicks -eq 0 ]]; then
  echo "a click 2 px inside a maximized tile's shared edge never reached the window"
  exit 1
fi
