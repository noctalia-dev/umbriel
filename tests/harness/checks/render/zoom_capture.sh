#!/usr/bin/env bash
# With no effect presets and in_capture off, a zoomed output still hands captures the unzoomed frame.
set -euo pipefail
source "$UMBRIEL_HARNESS_LIB"
readonly IMAGE="$UMBRIEL_RUNTIME_DIR/zoom-capture.png"
cat >> "$UMBRIEL_CONFIG" <<'EOF'

[colors]
backdrop = "#000000FF"
EOF
"$UMBRIEL" msg config-reload > /dev/null

# A red 200x200 overlay square at the top-left corner; "ready" follows its first frame.
readonly LAYER_LOG="$UMBRIEL_RUNTIME_DIR/layer.log"
"$UMBRIEL_LAYER_CLIENT" HEADLESS-1 0 overlay-layer > "$LAYER_LOG" 2>&1 &
await_events "$LAYER_LOG" ready 1
red_at() {
  local r g b
  grim -s 1 -o HEADLESS-1 "$IMAGE"
  read -r r g b < <("$UMBRIEL_PIXEL_PROBE" "$IMAGE" pixel "$1" 100)
  (( r > 200 && g < 50 && b < 50 ))
}
red_at 50 || { echo "the overlay square is not drawn"; exit 1; }

# Zoomed 1.25x about x = 100 the square's edge would show at 225.
"$UMBRIEL_POINTER_CLIENT" 1280 720 move 100 100 > /dev/null
"$UMBRIEL" msg zoom-in > /dev/null
"$UMBRIEL" settle > /dev/null
if red_at 212; then
  echo "a capture with in_capture off received the zoomed frame"
  exit 1
fi
