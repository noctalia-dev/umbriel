#!/usr/bin/env bash
# harness: outputs=1
# The tile covers the float during a grab, then settles underneath it from the first released frame.
set -euo pipefail
source "$UMBRIEL_REPO/tests/harness/drag_settle_lib.sh"

settle_config scrolling
settle_sheet_rule overlay
"$UMBRIEL" msg config-reload > /dev/null
settle_map tile 800 600 0xFF00FF00
settle_map overlay 400 300 0xFFFF0000

rest=$(settle_red)
if ((rest < SETTLE_FLOOR)); then
  echo "floating overlay missing at rest (red=$rest)"
  exit 1
fi

# Grab the exposed left edge of the tile, clear of the centered overlay.
read -r x y w h < <(settle_box tile)
settle_press "${SETTLE_OUTPUT_W}x${SETTLE_OUTPUT_H}" $((x + w / 10)) $((y + h / 2)) release
"$UMBRIEL" clock-freeze
"$UMBRIEL" clock-advance 16 > /dev/null
held=$(settle_red)
pointer_release
"$UMBRIEL" clock-advance 16 > /dev/null
released=$(settle_red)
settle_require_deforming "tiled release"
moving=$(settle_red)
# Run out the slow spring on the frozen clock.
"$UMBRIEL" clock-advance 30000 > /dev/null
"$UMBRIEL" clock-resume
"$UMBRIEL" settle > /dev/null
landed=$(settle_red)
echo "red pixels: rest=$rest held=$held released=$released moving=$moving landed=$landed"

min_visible=$((rest * 9 / 10))
if ((held > rest / 10 || released < min_visible || moving < min_visible || landed < min_visible)); then
  echo "overlay should be covered only during grab"
  exit 1
fi
