#!/usr/bin/env bash
# harness: outputs=1
# The spread's workspace strip shows a live miniature of each workspace along the left edge of a vertical-axis output.
# Dropping a card on a tile moves its window there and keeps the spread open; clicking a tile closes the spread onto
# that workspace; with workspace_strip = false there is no strip to drop on.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"

readonly BTN_LEFT=272
readonly EVENTS="$UMBRIEL_RUNTIME_DIR/overview-events.log"
readonly IMAGE="$UMBRIEL_RUNTIME_DIR/strip.png"
readonly GREEN='g > 0.8 && r < 0.1 && b < 0.1'
# 1280x720, three workspaces: 160x90 thumbs at x 16, y 180 + 124 * (index - 1); the grid keeps x >= 192.
readonly TILE_X=96
readonly CARD_X=736

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[output."HEADLESS-1"]
workspaces = 3

[overview]
background_blur = false
shortcuts = false

[animation.overview]
duration_ms = 100
EOF
"$UMBRIEL" msg config-reload > /dev/null

pointer() {
  "$UMBRIEL_POINTER_CLIENT" 1280 720 "$@"
}

tile_y() {
  echo $((180 + 124 * ($1 - 1) + 45))
}

thumb_region() {
  echo "160x90+16+$((180 + 124 * ($1 - 1)))"
}

green_in_thumb() {
  grim "$IMAGE"
  "$UMBRIEL_PIXEL_PROBE" "$IMAGE" count "$GREEN" "$(thumb_region "$1")"
}

ws_id() {
  "$UMBRIEL" workspaces --json | jq -r --argjson index "$1" '.[] | select(.output == "HEADLESS-1" and .index == $index) | .id'
}

window_workspace() {
  "$UMBRIEL" windows --json | jq -r '.[] | select(.title == "strip-1") | .workspace'
}

active_index() {
  "$UMBRIEL" workspaces --json | jq -r '.[] | select(.output == "HEADLESS-1" and .active) | .index'
}

"$UMBRIEL" subscribe overview > "$EVENTS" &
state() { jq -s -r 'map(select(.event == "overview")) | last | "\(.data.open) \(.data.mode)"' "$EVENTS"; }

FILL_COLOR=0xFF00FF00 "$UMBRIEL_UNMAP_CLIENT" strip-1 1200 700 > "$UMBRIEL_RUNTIME_DIR/strip-1.log" 2>&1 &
for _ in $(seq 60); do
  [[ $("$UMBRIEL" windows --json | jq length) -eq 1 ]] && break
  sleep 0.05
done
"$UMBRIEL" settle

pointer move 640 360
"$UMBRIEL" msg overview-open spread > /dev/null
"$UMBRIEL" settle

# The window's live content shows in its workspace's miniature, and nowhere else in the strip.
if (($(green_in_thumb 1) < 200 || $(green_in_thumb 2) > 0)); then
  echo "RED: the miniature of workspace 1 does not show the window (green in thumbs 1/2: $(green_in_thumb 1)/$(green_in_thumb 2))"
  exit 1
fi

# Drop the card on the second tile: the window moves there, the spread stays open, and the miniatures follow.
pointer move "$CARD_X" 360 press "$BTN_LEFT" move $((CARD_X + 14)) 360 move "$TILE_X" "$(tile_y 2)" release "$BTN_LEFT"
"$UMBRIEL" settle
if [[ $(window_workspace) != "$(ws_id 2)" ]]; then
  echo "RED: dropping the card on tile 2 did not move the window there: $("$UMBRIEL" windows --json)"
  exit 1
fi
if [[ $(state) != "true spread" ]]; then
  echo "RED: the drop closed the spread (state: $(state))"
  exit 1
fi
if (($(green_in_thumb 2) < 200 || $(green_in_thumb 1) > 0)); then
  echo "RED: the miniatures did not follow the move (green in thumbs 1/2: $(green_in_thumb 1)/$(green_in_thumb 2))"
  exit 1
fi

# Clicking the third tile closes the spread onto workspace 3.
pointer move "$TILE_X" "$(tile_y 3)" press "$BTN_LEFT" release "$BTN_LEFT"
"$UMBRIEL" settle
if [[ $(active_index) != 3 || $(state) != false* ]]; then
  echo "RED: clicking tile 3 did not close onto workspace 3 (active $(active_index), state $(state))"
  exit 1
fi

# Pinning the window under a held press re-cards it; moving on and releasing must not touch the old card.
window_id=$("$UMBRIEL" windows --json | jq -r '.[] | select(.title == "strip-1") | .id')
"$UMBRIEL" msg window-focus "$window_id" > /dev/null
"$UMBRIEL" settle
"$UMBRIEL" msg overview-open spread > /dev/null
"$UMBRIEL" settle
pointer_hold 1280 720 move "$CARD_X" 360 press "$BTN_LEFT" \
  -- move $((CARD_X + 14)) 360 move "$TILE_X" "$(tile_y 1)" release "$BTN_LEFT"
"$UMBRIEL" msg window-toggle-pinned > /dev/null
pointer_release
"$UMBRIEL" settle
if [[ $("$UMBRIEL" windows --json | jq -r '.[] | select(.title == "strip-1") | .pinned') != true ]]; then
  echo "RED: the window pinned under a held press did not survive the release: $("$UMBRIEL" windows --json)"
  exit 1
fi
"$UMBRIEL" msg window-toggle-pinned > /dev/null
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" settle

# Below drag_threshold a short press-and-move stays a click that closes the spread onto the card; at the threshold
# the card drags and a release over its own workspace keeps the spread open.
sed -i '/^\[overview\]$/a drag_threshold = 40' "$UMBRIEL_CONFIG"
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg overview-open spread > /dev/null
"$UMBRIEL" settle
pointer move "$CARD_X" 360 press "$BTN_LEFT" move $((CARD_X + 39)) 360 release "$BTN_LEFT"
"$UMBRIEL" settle
if [[ $(state) != false* ]]; then
  echo "RED: 39 px at drag_threshold = 40 did not stay a click (state: $(state))"
  exit 1
fi
"$UMBRIEL" msg overview-open spread > /dev/null
"$UMBRIEL" settle
pointer move "$CARD_X" 360 press "$BTN_LEFT" move $((CARD_X + 40)) 360 release "$BTN_LEFT"
"$UMBRIEL" settle
if [[ $(state) != "true spread" ]]; then
  echo "RED: 40 px at drag_threshold = 40 did not start a card drag (state: $(state))"
  exit 1
fi
if [[ $(window_workspace) != "$(ws_id 2)" ]]; then
  echo "RED: the threshold drag moved the window off workspace 2: $("$UMBRIEL" windows --json)"
  exit 1
fi
"$UMBRIEL" msg overview-close > /dev/null
"$UMBRIEL" settle

# Without the strip the grid takes the whole output and a drag toward the left edge drops nothing.
cat >> "$UMBRIEL_CONFIG" <<'EOF'

[overview.spread]
workspace_strip = false
EOF
"$UMBRIEL" msg config-reload > /dev/null
"$UMBRIEL" msg workspace-switch --index 2 > /dev/null
"$UMBRIEL" settle
before=$(window_workspace)
"$UMBRIEL" msg overview-open spread > /dev/null
"$UMBRIEL" settle
pointer move 640 360 press "$BTN_LEFT" move 654 360 move "$TILE_X" "$(tile_y 1)" release "$BTN_LEFT"
"$UMBRIEL" settle
if [[ $(window_workspace) != "$before" || $(state) != "true spread" ]]; then
  echo "RED: with workspace_strip = false a drag still moved the window or closed the spread (state $(state)): $("$UMBRIEL" windows --json)"
  exit 1
fi
"$UMBRIEL" msg overview-close > /dev/null

echo "GREEN: the strip mirrored the window live, took a dropped card to workspace 2, closed onto workspace 3 on click, and stays out with workspace_strip = false"
