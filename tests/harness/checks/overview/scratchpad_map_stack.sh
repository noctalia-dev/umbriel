#!/usr/bin/env bash
# A window that maps while a pad's cards are fading takes its place in the overview's stacking layers without being restacked across the pad's own scene tree. The mapped tile must land below the floating layers, but the fading pad card that outranks it is not its scene sibling: it lives under the pad tree, and placing the new card below it reorders across parents and corrupts the scene.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly WINDOW_TITLE=overview-pad-map-stack-workspace
readonly PAD_TITLE=overview-pad-map-stack-pad
readonly MAPPED_TITLE=overview-pad-map-stack-mapped
readonly OUT="$UMBRIEL_RUNTIME_DIR/stack-map"

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
enabled = true

[animation.windows_in]
enabled = false

[animation.windows_out]
enabled = false

[animation.overview]
enabled = true
duration_ms = 5000
curve = "linear"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[appearance.shadow]
enabled = false

[overview]
zoom = 0.5
background_blur = false
shortcuts = false

[[window_rule]]
match.title = "^overview-pad-map-stack-pad$"
default_floating = true
default_floating_size_px = { width = 300, height = 200 }
default_position = { x = 100, y = 120, anchor = "top_left" }
EOF
"$UMBRIEL" msg config-reload > /dev/null

window_of() { "$UMBRIEL" windows --json | jq -c --arg title "$1" '.[] | select(.title == $title)'; }

FILL_COLOR=0xFF996633 "$CLIENT" "$WINDOW_TITLE" 400 300 > "$UMBRIEL_RUNTIME_DIR/stack-map-workspace.log" 2>&1 &
FILL_COLOR=0xFF0000FF "$CLIENT" "$PAD_TITLE" 300 200 > "$UMBRIEL_RUNTIME_DIR/stack-map-pad.log" 2>&1 &
for _ in $(seq 80); do
  [[ -n "$(window_of "$PAD_TITLE")" ]] && break
  sleep 0.025
done
pad_id=$(window_of "$PAD_TITLE" | jq -r .id)
if [[ -z $pad_id ]]; then
  echo "pad client never mapped: $("$UMBRIEL" windows --json)"
  exit 1
fi
"$UMBRIEL" msg window-focus "$pad_id" > /dev/null
"$UMBRIEL" msg window-move-to-scratchpad > /dev/null
"$UMBRIEL" msg scratchpad-toggle > /dev/null
"$UMBRIEL" settle > /dev/null

# Midway through the opening the pad's floating card outranks the incoming tile but is not its scene sibling.
"$UMBRIEL" clock-freeze
"$UMBRIEL" msg overview-open > /dev/null
"$UMBRIEL" clock-advance 2500
FILL_COLOR=0xFF00FF00 "$CLIENT" "$MAPPED_TITLE" 200 150 > "$UMBRIEL_RUNTIME_DIR/stack-map-mapped.log" 2>&1 &
for _ in $(seq 80); do
  [[ -n "$(window_of "$MAPPED_TITLE")" ]] && break
  sleep 0.025
done
if [[ -z $(window_of "$MAPPED_TITLE") ]]; then
  echo "the mid-fade window never mapped: $(cat "$UMBRIEL_RUNTIME_DIR/stack-map-mapped.log")"
  exit 1
fi
"$UMBRIEL" clock-advance 2500
"$UMBRIEL" clock-resume > /dev/null
"$UMBRIEL" settle > /dev/null
grim "$OUT.png"

# The scene survived the restack and the new tile is carded in the settled overview.
read -r _ _ width height < <("$UMBRIEL_PIXEL_PROBE" "$OUT.png" bbox 'g > 0.5 && r < 0.2 && b < 0.2')
if ((width == 0 && height == 0)); then
  echo "the window mapped mid-fade has no card in the settled overview"
  exit 1
fi

echo "a window mapping mid-fade took its stacking place without restacking across the pad tree"
