#!/usr/bin/env bash
# Maximizing a tiled window to the usable-area edges must pass through the shared size animation instead of snapping,
# from its first frame. Leaving the edges or fullscreen must start from the box on screen.
# A solid client on the black headless output makes its presented width measurable before, during, and after the action.
set -euo pipefail

readonly CLIENT="${UMBRIEL_UNMAP_CLIENT:-./build-debug/tests/unmap-client}"
readonly CLIENT_LOG="$UMBRIEL_RUNTIME_DIR/maximize-to-edges-animation-client.log"
readonly BEFORE="$UMBRIEL_RUNTIME_DIR/maximize-to-edges-before.png"
readonly START="$UMBRIEL_RUNTIME_DIR/maximize-to-edges-start.png"
readonly DURING="$UMBRIEL_RUNTIME_DIR/maximize-to-edges-during.png"
readonly AFTER="$UMBRIEL_RUNTIME_DIR/maximize-to-edges-after.png"

# Within 2% of the client's #5577AA fill.
readonly FILL='r > 0.313 && r < 0.354 && g > 0.447 && g < 0.487 && b > 0.647 && b < 0.687'

# Measured on the middle row.
presented_width() { "$UMBRIEL_PIXEL_PROBE" "$1" count "$FILL" 1280x1+0+360; }
presented_box() { "$UMBRIEL_PIXEL_PROBE" "$1" bbox "$FILL"; }

cat >> "$UMBRIEL_CONFIG" <<'EOF'

[animation]
duration_ms = 2000
curve = "linear"

[appearance]
border_width = 0
outer_border_width = 0
corner_radius = 0

[layout]
gap = 40

[layout.scrolling]
default_extent_fraction = 0.5
EOF
"$UMBRIEL" msg config-reload > /dev/null

# Animation time only moves by clock-advance: the sample lands halfway through the 2000 ms linear timeline.
"$UMBRIEL" clock-freeze
"$CLIENT" "maximize-to-edges-animation" 1280 720 > "$CLIENT_LOG" 2>&1 &

for _ in $(seq 60); do
  "$UMBRIEL" windows --json | jq -e '.[] | select(.title == "maximize-to-edges-animation")' > /dev/null && break
  sleep 0.05
done
if ! grep -q '^mapped$' "$CLIENT_LOG"; then
  echo "maximize-to-edges client never mapped: $(cat "$CLIENT_LOG")"
  exit 1
fi

"$UMBRIEL" clock-advance 2500
"$UMBRIEL" settle
grim "$BEFORE"
before_width=$(presented_width "$BEFORE")

"$UMBRIEL" msg window-toggle-maximize-to-edges > /dev/null
"$UMBRIEL" clock-advance 1
grim "$START"
start_width=$(presented_width "$START")

"$UMBRIEL" clock-advance 999
grim "$DURING"
during_width=$(presented_width "$DURING")

"$UMBRIEL" clock-advance 2000
"$UMBRIEL" settle
grim "$AFTER"
after_width=$(presented_width "$AFTER")

if (( after_width - before_width < 300 )); then
  echo "maximize-to-edges did not substantially widen the window: before=$before_width after=$after_width"
  exit 1
fi
# Both edges move together: the window must not show its new width before the motion has started.
if (( start_width > before_width + 10 )); then
  echo "maximize-to-edges showed its new width before animating: before=$before_width start=$start_width"
  exit 1
fi
if (( during_width <= before_width + 10 || during_width >= after_width - 10 )); then
  echo "maximize-to-edges snapped instead of presenting an intermediate width: before=$before_width during=$during_width after=$after_width"
  exit 1
fi

# Entering fullscreen from the edges grows from the box on screen, without dropping back to the column first.
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
"$UMBRIEL" clock-advance 1
grim "$START"
fullscreen_start_width=$(presented_width "$START")
if (( fullscreen_start_width < after_width - 10 )); then
  echo "fullscreen from maximize-to-edges dropped back to its column first: edges=$after_width start=$fullscreen_start_width"
  exit 1
fi

# The client never redraws at its tile size, so a motion back to the tile starts only after a 150 ms wait.
finish_motion() {
  "$UMBRIEL" clock-advance 200
  "$UMBRIEL" clock-advance 2500
  "$UMBRIEL" settle
}

expect_leaves_from_screen() {
  local action=$1 rest start restored_width
  finish_motion
  grim "$AFTER"
  rest=$(presented_box "$AFTER")

  "$UMBRIEL" msg "$action" > /dev/null
  "$UMBRIEL" clock-advance 1
  grim "$START"
  start=$(presented_box "$START")
  if [[ $start != "$rest" ]]; then
    echo "$action changed the window's box before animating: rest='$rest' start='$start'"
    exit 1
  fi

  finish_motion
  grim "$AFTER"
  restored_width=$(presented_width "$AFTER")
  if (( restored_width != before_width )); then
    echo "$action did not return the window to its tile: before=$before_width restored=$restored_width"
    exit 1
  fi
}

# The first toggle only returns to the edges, which fullscreen covered.
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
expect_leaves_from_screen window-toggle-maximize-to-edges
"$UMBRIEL" msg window-toggle-fullscreen > /dev/null
expect_leaves_from_screen window-toggle-fullscreen

echo "maximize-to-edges animated through an intermediate width: $before_width -> $during_width -> $after_width"
